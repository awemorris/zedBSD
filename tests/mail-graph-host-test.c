/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Mail's Microsoft Graph adapter (mailsync/graph.c,
 * graph-read.c, graph-fetch.c, graph-write.c) with libonline, accountd-fake and
 * tests/online-fake/{server.py,graph_mail.py}.  The folders and messages of a
 * made mailbox are copied into an account's table, and the table is compared
 * with what the service holds.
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
#include "userland/desktop/mailsync/waiting.h"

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

/* The records of a table, one by one. */
struct snapshot {
	char **keys;
	void **values;
	size_t *lengths;
	size_t count;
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

/* What the page callback of a sync keeps from one page to the next. */
struct sync_context {
	struct mail_env *env;
	struct mb_folder folder;
	struct ol_page last;
	unsigned skipped;
};

/* The mailbox of the message tests: an inbox and an archive. */
#define MAIL_FOLDERS \
	"{\"id\":\"F-IN\",\"name\":\"Inbox\",\"well_known\":\"inbox\",\"parent\":null,\"unread\":0}," \
	"{\"id\":\"F-AR\",\"name\":\"Archive\",\"well_known\":\"archive\",\"parent\":null,\"unread\":0}"

/* The data of the message tests, built before it is served. */
static char g_data[524288];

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
static int64_t role_requests(void);
static void test_again(void);
static void add_folder(char *data, size_t room, const char *id, const char *name, const char *parent, const char *well_known);
static void test_tree(void);
static void test_limits(void);
static void snapshot_take(struct ol_db *db, struct snapshot *taken);
static void snapshot_free(struct snapshot *taken);
static size_t snapshot_differences(const struct snapshot *before, const struct snapshot *after, char *first, size_t room);
static unsigned folders_outcome(struct mail_env *env, char *word, size_t room);
static void change(const char *command);
static void put_mail(struct ol_db *db, const char *folder_id);
static int has_record(struct ol_db *db, const char *prefix, const char *folder_id, const char *suffix);
static void load_example(struct mail_env *env, const char *name, const char *data);
static void test_changes(void);
static void fail_unchanged(struct mail_env *env, const char *plan, unsigned expected);
static void test_failures(void);
static void test_missing_inbox(void);
static void test_other_link(void);
static void test_stopped_between(void);
static void test_new_inbox(void);
static void data_begin(const char *settings);
static void append_element(char *data, size_t room, const char *element);
static void add_message(const char *id, const char *folder, int64_t date, int read);
static void data_end(void);
static void page_release(struct ol_page *page);
static void fetch_page(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static unsigned sync_folder(struct mail_env *env, const char *folder_id, unsigned *skipped);
static int item_read(struct ol_db *db, const char *folder_id, const char *id, struct mb_item *item);
static size_t items_live(struct ol_db *db, const char *folder_id);
static int64_t requests(const char *key);
static void check_message(struct ol_db *db, const char *folder_id, const char *id, int64_t date, int read);
static void snapshot_prefix(struct ol_db *db, const char *prefix, struct snapshot *taken);
static void test_first_copy(void);
static void env_reopen(struct mail_env *env);
static void add_messages(const char *prefix, const char *folder, int count, int64_t newest);
static void put_change(const char *id, const char *folder, int64_t date);
static int has_message(struct mail_env *env, const char *folder_id, const char *id);
static void sync_ok(struct mail_env *env, const char *folder_id);
static void sync_fails(struct mail_env *env, const char *plan, const char *folder_id, unsigned expected);
static void test_parts(void);
static void test_move(void);
static void test_odd_elements(void);
static void test_resume(void);
static void test_expired(void);
static void test_old_messages(void);
static void test_many_old(void);
static void test_bad_links(void);
static void test_old_look_fails(void);
static unsigned body_call(struct mail_env *env, const char *id, int output);
static void check_body(int output, size_t size);
static int scratch_file(const struct mail_env *env, const char *name);
static unsigned search_call(struct mail_env *env, const char *text, int64_t serial, struct ol_batch **batch, int *more);
static size_t found_count(struct ol_db *db, const char *serial);
static void test_bodies(void);
static void test_search(void);
static unsigned write_read(struct mail_env *env, const char *folder_id, const char *id, int read, char *word, size_t room);
static unsigned write_move(struct mail_env *env, const char *folder_id, const char *id, const char *to_id, char **new_id);
static unsigned write_remove(struct mail_env *env, const char *folder_id, const char *id);
static unsigned write_where(struct mail_env *env, const char *folder_id, const char *id, char now[MB_STREAM_ROOM]);
static const char *server_folder(struct mj_value *data, const char *id);
static int server_read(struct mj_value *data, const char *id);
static int deleted_from(struct mj_value *data, const char *id, const char *folder);
static void check_write(struct mj_value *data, size_t at, const char *method, const char *path, const char *key, const char *value);
static void check_folder_of(const char *id, const char *folder);
static void writes_open(struct mail_env *env, const char *name, const char *data);
static void test_writes(void);
static void test_write_refusals(void);
static void test_write_fallback(void);
static void test_write_answers(void);
static void test_write_names(void);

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
	test_again();
	test_tree();
	test_limits();
	test_changes();
	test_failures();
	test_missing_inbox();
	test_other_link();
	test_stopped_between();
	test_new_inbox();
	test_first_copy();
	test_parts();
	test_move();
	test_odd_elements();
	test_resume();
	test_expired();
	test_old_messages();
	test_many_old();
	test_bad_links();
	test_old_look_fails();
	test_bodies();
	test_search();
	test_writes();
	test_write_refusals();
	test_write_fallback();
	test_write_answers();
	test_write_names();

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
	size_t written;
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
	written = 0U;
	while (written < body_length) {
		sent = write(fd, body + written, body_length - written);
		CHECK(sent > 0);
		written += (size_t)sent;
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

/* Counts the requests for the ids of the parts since the last reset. */
static int64_t
role_requests(void)
{
	static const char *const names[] = {
		"inbox", "sentitems", "drafts", "archive", "deleteditems", "junkemail", "outbox"
	};
	struct mj_value *stats;
	struct mj_value *counts;
	char key[128];
	int64_t total;
	int64_t number;
	size_t at;
	int error;

	stats = control_get("/stats");
	counts = ol_json_object(stats, "counts");
	CHECK(counts != NULL);
	total = 0;
	for (at = 0U; at < sizeof(names) / sizeof(names[0]); at++) {
		(void)snprintf(key, sizeof(key), "GET /v1.0/me/mailFolders/%s", names[at]);
		number = 0;
		error = ol_json_integer(counts, key, &number);
		if (error == 0)
			total += number;
	}
	mj_free(stats);
	return total;
}

/* A second copy asks for no part and changes nothing; a month later it asks again. */
static void
test_again(void)
{
	struct mail_env env;
	uint64_t before;
	uint64_t after;
	int64_t asked;

	serve(EXAMPLE);
	env_open(&env, "again");
	folders_call(&env, OL_DONE);
	asked = role_requests();
	CHECK(asked == 7);

	control_call("POST", "/reset", "{}", NULL);
	before = ol_db_serial(env.db);
	folders_call(&env, OL_DONE);
	after = ol_db_serial(env.db);
	asked = role_requests();
	CHECK(asked == 0);
	CHECK(before == after);

	g_now += 31LL * 24LL * 3600LL;
	control_call("POST", "/reset", "{}", NULL);
	folders_call(&env, OL_DONE);
	asked = role_requests();
	CHECK(asked == 7);

	env_close(&env);
}

/* Appends one folder to the data of a mailbox; a NULL parent is the top. */
static void
add_folder(
	char *data,
	size_t room,
	const char *id,
	const char *name,
	const char *parent,
	const char *well_known)
{
	char element[512];
	char above[128];
	char part[64];
	int written;

	(void)snprintf(above, sizeof(above), "null");
	if (parent != NULL)
		(void)snprintf(above, sizeof(above), "\"%s\"", parent);
	(void)snprintf(part, sizeof(part), "null");
	if (well_known != NULL)
		(void)snprintf(part, sizeof(part), "\"%s\"", well_known);
	written = snprintf(element, sizeof(element),
			   "{\"id\":\"%s\",\"name\":\"%s\",\"parent\":%s,\"well_known\":%s,\"unread\":0}",
			   id, name, above, part);
	CHECK(written > 0 && (size_t)written < sizeof(element));

	append_element(data, room, element);
}

/* Three hundred folders four deep, over many pages, with ids that need encoding. */
static void
test_tree(void)
{
	static char ids[300][32];
	static char data[65536];
	struct mail_env env;
	struct mb_folder *folders;
	const struct mb_folder *folder;
	char parent[MB_STREAM_ROOM];
	char name[32];
	int above[300];
	size_t count;
	size_t length;
	int compare;
	int error;
	int i;

	/* One inbox, five folders, four in each, three in each of those, and the rest below. */
	(void)snprintf(data, sizeof(data), "{\"page_size\":7,\"folders\":[");
	for (i = 0; i < 300; i++) {
		if (i == 0)
			(void)snprintf(ids[i], sizeof(ids[i]), "F-IN");
		else
			(void)snprintf(ids[i], sizeof(ids[i]), "id=%d/+x", i);
		above[i] = -1;
		if (i >= 6 && i < 26)
			above[i] = 1 + (i - 6) / 4;
		if (i >= 26 && i < 86)
			above[i] = 6 + (i - 26) / 3;
		if (i >= 86)
			above[i] = 26 + (i - 86) % 60;
		(void)snprintf(name, sizeof(name), "n%d", i);
		add_folder(data, sizeof(data), ids[i], name, above[i] >= 0 ? ids[above[i]] : NULL, i == 0 ? "inbox" : NULL);
	}
	length = strlen(data);
	CHECK(length + 3U < sizeof(data));
	memcpy(data + length, "]}", 3U);

	serve(data);
	env_open(&env, "tree");
	folders_call(&env, OL_DONE);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 300U);
	for (i = 0; i < 300; i++) {
		folder = find_folder(folders, count, ids[i]);
		CHECK(folder != NULL);
		parent[0] = '\0';
		if (above[i] >= 0) {
			error = mb_stream(ids[above[i]], parent);
			CHECK(error == 0);
		}
		compare = strcmp(folder->parent, parent);
		CHECK(compare == 0);
	}
	mb_folders_free(folders, count);
	env_close(&env);
}

/* Folders past the tenth depth and past two thousand are left out. */
static void
test_limits(void)
{
	static char data[262144];
	struct mail_env env;
	struct mb_folder *folders;
	const struct mb_folder *folder;
	char id[32];
	char parent[32];
	size_t count;
	size_t length;
	int error;
	int i;

	/* A chain of twelve folders. */
	(void)snprintf(data, sizeof(data), "{\"folders\":[");
	add_folder(data, sizeof(data), "F-IN", "Inbox", NULL, "inbox");
	for (i = 1; i <= 12; i++) {
		(void)snprintf(id, sizeof(id), "D%d", i);
		(void)snprintf(parent, sizeof(parent), "D%d", i - 1);
		add_folder(data, sizeof(data), id, id, i == 1 ? NULL : parent, NULL);
	}
	length = strlen(data);
	memcpy(data + length, "]}", 3U);
	serve(data);
	env_open(&env, "depth");
	folders_call(&env, OL_DONE);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 11U);
	folder = find_folder(folders, count, "D10");
	CHECK(folder != NULL);
	folder = find_folder(folders, count, "D11");
	CHECK(folder == NULL);
	mb_folders_free(folders, count);
	env_close(&env);

	/* More folders than a table holds. */
	(void)snprintf(data, sizeof(data), "{\"folders\":[");
	add_folder(data, sizeof(data), "F-IN", "Inbox", NULL, "inbox");
	for (i = 1; i <= 2100; i++) {
		(void)snprintf(id, sizeof(id), "M%d", i);
		add_folder(data, sizeof(data), id, id, NULL, NULL);
	}
	length = strlen(data);
	memcpy(data + length, "]}", 3U);
	serve(data);
	env_open(&env, "many");
	folders_call(&env, OL_DONE);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == MB_FOLDERS_MAX);
	mb_folders_free(folders, count);
	env_close(&env);
}

/* Takes every key and value of a table, in the order of the keys. */
static void
snapshot_take(
	struct ol_db *db,
	struct snapshot *taken)
{
	snapshot_prefix(db, "", taken);
}

/* Takes the keys and values under a prefix, in the order of the keys. */
static void
snapshot_prefix(
	struct ol_db *db,
	const char *prefix,
	struct snapshot *taken)
{
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *after;
	void *value;
	size_t length;
	size_t count;
	int error;

	memset(taken, 0, sizeof(*taken));
	count = ol_db_count(db, prefix);
	taken->keys = calloc(count + 1U, sizeof(*taken->keys));
	taken->values = calloc(count + 1U, sizeof(*taken->values));
	taken->lengths = calloc(count + 1U, sizeof(*taken->lengths));
	CHECK(taken->keys != NULL && taken->values != NULL && taken->lengths != NULL);

	after = NULL;
	for (;;) {
		error = ol_db_next(db, prefix, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		CHECK(error == 0);
		CHECK(taken->count < count);
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;
		value = NULL;
		length = 0U;
		error = ol_db_get(db, key, &value, &length);
		CHECK(error == 0);
		taken->keys[taken->count] = strdup(key);
		CHECK(taken->keys[taken->count] != NULL);
		taken->values[taken->count] = value;
		taken->lengths[taken->count] = length;
		taken->count++;
	}
	CHECK(taken->count == count);
}

/* Releases a snapshot. */
static void
snapshot_free(
	struct snapshot *taken)
{
	size_t at;

	for (at = 0U; at < taken->count; at++) {
		free(taken->keys[at]);
		free(taken->values[at]);
	}
	free(taken->keys);
	free(taken->values);
	free(taken->lengths);
	memset(taken, 0, sizeof(*taken));
}

/* Counts the keys added, removed or changed; first gets one of them. */
static size_t
snapshot_differences(
	const struct snapshot *before,
	const struct snapshot *after,
	char *first,
	size_t room)
{
	const char *key;
	size_t a;
	size_t b;
	size_t different;
	int compare;
	int same;

	a = 0U;
	b = 0U;
	different = 0U;
	while (a < before->count || b < after->count) {
		if (a == before->count)
			compare = 1;
		else if (b == after->count)
			compare = -1;
		else
			compare = strcmp(before->keys[a], after->keys[b]);
		key = NULL;
		if (compare < 0) {
			key = before->keys[a];
			a++;
		} else if (compare > 0) {
			key = after->keys[b];
			b++;
		} else {
			same = before->lengths[a] == after->lengths[b];
			if (same)
				same = memcmp(before->values[a], after->values[b], before->lengths[a]) == 0;
			if (!same)
				key = before->keys[a];
			a++;
			b++;
		}
		if (key == NULL)
			continue;
		if (different == 0U && first != NULL)
			(void)snprintf(first, room, "%s", key);
		different++;
	}
	return different;
}

/* Copies the folders once and gives how it ended and its word. */
static unsigned
folders_outcome(
	struct mail_env *env,
	char *word,
	size_t room)
{
	struct ol_outcome outcome;
	unsigned kind;

	memset(&outcome, 0, sizeof(outcome));
	env->remote->folders(&env->line, &outcome);
	kind = outcome.kind;
	if (word != NULL)
		(void)snprintf(word, room, "%s", outcome.word);
	ol_outcome_clear(&outcome);
	return kind;
}

/* Changes the fake mailbox. */
static void
change(
	const char *command)
{
	control_call("POST", "/change", command, NULL);
}

/* Puts one message and a mark under a folder's stream. */
static void
put_mail(
	struct ol_db *db,
	const char *folder_id)
{
	char stream[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	char mark[64];
	struct ol_batch *batch;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	error = mb_key(stream, "x", key);
	CHECK(error == 0);
	(void)snprintf(mark, sizeof(mark), "m/%s", stream);
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = ol_batch_put(batch, key, "item", 4U);
	CHECK(error == 0);
	error = ol_batch_put(batch, mark, "mark", 4U);
	CHECK(error == 0);
	error = ol_db_commit(db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Tells whether the key prefix + the folder's stream + suffix is in the table. */
static int
has_record(
	struct ol_db *db,
	const char *prefix,
	const char *folder_id,
	const char *suffix)
{
	char stream[MB_STREAM_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	(void)snprintf(key, sizeof(key), "%s%s%s", prefix, stream, suffix);
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error == ENOENT)
		return 0;
	CHECK(error == 0);
	free(value);
	return 1;
}

/* Fills the mailbox, opens an account and copies the folders once. */
static void
load_example(
	struct mail_env *env,
	const char *name,
	const char *data)
{
	serve(data);
	env_open(env, name);
	folders_call(env, OL_DONE);
}

/* A change rewrites its one record; a folder removed takes its mail along. */
static void
test_changes(void)
{
	struct mail_env env;
	struct snapshot before;
	struct snapshot after;
	struct mb_folder *folders;
	const struct mb_folder *folder;
	char first[OL_DB_KEY_MAX + 1U];
	char expected[OL_DB_KEY_MAX + 1U];
	char stream[MB_STREAM_ROOM];
	size_t different;
	size_t count;
	int compare;
	int there;
	int error;

	load_example(&env, "changes", EXAMPLE);

	/* A new name and count. */
	change("{\"op\":\"folder_put\",\"id\":\"F-SE\",\"name\":\"SECRET_MAIL_NAME_55\",\"unread\":5}");
	snapshot_take(env.db, &before);
	folders_call(&env, OL_DONE);
	snapshot_take(env.db, &after);
	different = snapshot_differences(&before, &after, first, sizeof(first));
	CHECK(different == 1U);
	error = mb_stream("F-SE", stream);
	CHECK(error == 0);
	(void)snprintf(expected, sizeof(expected), "k/folder/%s", stream);
	compare = strcmp(first, expected);
	CHECK(compare == 0);
	snapshot_free(&before);
	snapshot_free(&after);

	/* A removed folder, with one inside it, and the mail of both. */
	put_mail(env.db, "F-PR");
	put_mail(env.db, "F-27");
	change("{\"op\":\"folder_remove\",\"id\":\"F-PR\"}");
	folders_call(&env, OL_DONE);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 2U);
	folder = find_folder(folders, count, "F-PR");
	CHECK(folder == NULL);
	folder = find_folder(folders, count, "F-27");
	CHECK(folder == NULL);
	mb_folders_free(folders, count);
	there = has_record(env.db, "i/", "F-PR", "/x");
	CHECK(!there);
	there = has_record(env.db, "i/", "F-27", "/x");
	CHECK(!there);
	there = has_record(env.db, "m/", "F-PR", "");
	CHECK(!there);
	there = has_record(env.db, "m/", "F-27", "");
	CHECK(!there);

	env_close(&env);
}

/* Runs with a plan that fails and checks that no key or value changed. */
static void
fail_unchanged(
	struct mail_env *env,
	const char *plan,
	unsigned expected)
{
	struct snapshot before;
	struct snapshot after;
	unsigned kind;
	size_t different;

	/* A new session has no wait left over from the failure before. */
	session_close(env);
	session_open(env);
	control_call("POST", "/plan", plan, NULL);
	snapshot_take(env->db, &before);
	kind = folders_outcome(env, NULL, 0U);
	control_call("POST", "/plan", "[]", NULL);
	if (expected == OL_DONE)
		CHECK(kind != OL_DONE);
	else
		CHECK(kind == expected);
	snapshot_take(env->db, &after);
	different = snapshot_differences(&before, &after, NULL, 0U);
	CHECK(different == 0U);
	snapshot_free(&before);
	snapshot_free(&after);
}

/* A request that fails leaves the table as it was. */
static void
test_failures(void)
{
	struct mail_env env;
	struct mb_folder *folders;
	size_t count;
	int error;

	load_example(&env, "failures", "{\"page_size\":2,\"folders\":[" EXAMPLE_FOLDERS "]}");
	change("{\"op\":\"folder_put\",\"id\":\"F-SE\",\"name\":\"Sent\"}");
	g_now += 31LL * 24LL * 3600LL;

	/* The second page of the list. */
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1.0/me/mailFolders$\",\"from\":2,\"count\":null},"
		       "\"do\":{\"status\":500,\"reason\":\"generalException\"}}]", OL_SERVER);

	/* A list of children. */
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"/childFolders$\",\"count\":null},"
		       "\"do\":{\"status\":429,\"reason\":\"activityLimitReached\",\"retry_after\":5}}]", OL_WAIT);

	/* A part refused. */
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1.0/me/mailFolders/sentitems$\",\"count\":null},"
		       "\"do\":{\"status\":403,\"reason\":\"ErrorAccessDenied\"}}]", OL_DENIED);

	/* A reply cut short, and one that is not JSON. */
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1.0/me/mailFolders$\",\"count\":null},"
		       "\"do\":{\"cut_body\":true}}]", OL_DONE);
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1.0/me/mailFolders$\",\"count\":null},"
		       "\"do\":{\"bad_json\":true}}]", OL_BROKEN);

	/* A folder whose children are gone has none; the others are copied. */
	session_close(&env);
	session_open(&env);
	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"/childFolders$\",\"count\":null},"
		     "\"do\":{\"status\":404,\"reason\":\"ErrorItemNotFound\"}}]", NULL);
	folders_call(&env, OL_DONE);
	control_call("POST", "/plan", "[]", NULL);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 3U);
	check_folder(folders, count, "F-SE", "Sent", MB_ROLE_SENT, NULL, 0);
	check_folder(folders, count, "F-PR", "Projects", MB_ROLE_NONE, NULL, 0);
	mb_folders_free(folders, count);

	env_close(&env);
}

/* A list without an inbox, or none at all, changes nothing. */
static void
test_missing_inbox(void)
{
	struct mail_env env;
	struct snapshot before;
	struct snapshot after;
	char word[65];
	unsigned kind;
	size_t different;
	int compare;

	load_example(&env, "noinbox", EXAMPLE);

	/* Nothing listed. */
	change("{\"op\":\"load\",\"data\":{\"folders\":[]}}");
	fail_unchanged(&env, "[]", OL_BROKEN);

	/* Every folder but the inbox. */
	change("{\"op\":\"load\",\"data\":" EXAMPLE "}");
	change("{\"op\":\"folder_remove\",\"id\":\"F-IN\"}");
	fail_unchanged(&env, "[]", OL_BROKEN);

	/* No list, as an account without a mailbox has. */
	change("{\"op\":\"load\",\"data\":" EXAMPLE "}");
	session_close(&env);
	session_open(&env);
	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"^/v1.0/me/mailFolders$\",\"count\":null},"
		     "\"do\":{\"status\":404,\"reason\":\"MailboxNotEnabledForRESTAPI\"}}]", NULL);
	snapshot_take(env.db, &before);
	kind = folders_outcome(&env, word, sizeof(word));
	control_call("POST", "/plan", "[]", NULL);
	CHECK(kind == OL_DENIED);
	compare = strcmp(word, "no_mailbox");
	CHECK(compare == 0);
	snapshot_take(env.db, &after);
	different = snapshot_differences(&before, &after, NULL, 0U);
	CHECK(different == 0U);
	snapshot_free(&before);
	snapshot_free(&after);

	env_close(&env);
}

/* A next link to another place is not followed and changes nothing. */
static void
test_other_link(void)
{
	struct mail_env env;

	load_example(&env, "otherlink", EXAMPLE);
	change("{\"op\":\"load\",\"data\":{\"page_size\":2,\"bad_next\":\"https://127.0.0.1:1/v1.0/x\",\"folders\":[" EXAMPLE_FOLDERS "]}}");
	fail_unchanged(&env, "[]", OL_BROKEN);
	env_close(&env);
}

/* A stop after the mail was forgotten and before the records were removed. */
static void
test_stopped_between(void)
{
	struct mail_env env;
	char stream[MB_STREAM_ROOM];
	int there;
	int error;

	load_example(&env, "stopped", EXAMPLE);
	put_mail(env.db, "F-PR");
	put_mail(env.db, "F-27");
	change("{\"op\":\"folder_remove\",\"id\":\"F-PR\"}");

	/* The mail is gone, the records are not. */
	error = mb_stream("F-PR", stream);
	CHECK(error == 0);
	error = ol_sync_forget(env.db, stream);
	CHECK(error == 0);
	error = mb_stream("F-27", stream);
	CHECK(error == 0);
	error = ol_sync_forget(env.db, stream);
	CHECK(error == 0);
	there = has_record(env.db, "k/folder/", "F-PR", "");
	CHECK(there);

	folders_call(&env, OL_DONE);
	there = has_record(env.db, "k/folder/", "F-PR", "");
	CHECK(!there);
	there = has_record(env.db, "k/folder/", "F-27", "");
	CHECK(!there);
	env_close(&env);
}

/* An inbox with a new id is found by asking for the parts again. */
static void
test_new_inbox(void)
{
	struct mail_env env;
	struct mb_folder *folders;
	size_t count;
	int64_t asked;
	int error;

	load_example(&env, "newinbox", EXAMPLE);
	change("{\"op\":\"folder_remove\",\"id\":\"F-IN\"}");
	change("{\"op\":\"folder_put\",\"id\":\"SECRET_MAIL_ID_66\",\"name\":\"Inbox\",\"well_known\":\"inbox\",\"parent\":null,\"unread\":1}");
	control_call("POST", "/reset", "{}", NULL);
	folders_call(&env, OL_DONE);
	asked = role_requests();
	CHECK(asked == 7);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	check_folder(folders, count, "SECRET_MAIL_ID_66", "Inbox", MB_ROLE_INBOX, NULL, 1);
	mb_folders_free(folders, count);
	env_close(&env);
}

/* Starts the data of a mailbox with messages; settings are extra members. */
static void
data_begin(
	const char *settings)
{
	int written;

	written = snprintf(g_data, sizeof(g_data), "{%s\"folders\":[" MAIL_FOLDERS "],\"messages\":[", settings);
	CHECK(written > 0 && (size_t)written < sizeof(g_data));
}

/* Joins one element to the list that ends data. */
static void
append_element(
	char *data,
	size_t room,
	const char *element)
{
	size_t used;
	size_t length;

	used = strlen(data);
	length = strlen(element);
	CHECK(used + length + 2U < room);
	if (data[used - 1U] != '[') {
		data[used] = ',';
		used++;
	}
	memcpy(data + used, element, length + 1U);
}

/* Appends one message, whose words all come from its id. */
static void
add_message(
	const char *id,
	const char *folder,
	int64_t date,
	int read)
{
	char element[1024];
	const char *seen;
	int written;

	seen = "false";
	if (read)
		seen = "true";
	written = snprintf(element, sizeof(element),
			   "{\"id\":\"%s\",\"folder\":\"%s\",\"subject\":\"subject %s\","
			   "\"from\":[\"Sender %s\",\"%s@example.com\"],\"to\":[[\"To\",\"to@example.com\"]],"
			   "\"cc\":[[\"Cc\",\"cc@example.com\"]],\"date\":%lld,\"read\":%s,\"draft\":false,"
			   "\"file\":true,\"mid\":\"<%s@example.com>\",\"preview\":\"preview %s\"}",
			   id, folder, id, id, id, (long long)date, seen, id, id);
	CHECK(written > 0 && (size_t)written < sizeof(element));
	append_element(g_data, sizeof(g_data), element);
}

/* Closes the data of a mailbox. */
static void
data_end(void)
{
	size_t length;

	length = strlen(g_data);
	CHECK(length + 3U < sizeof(g_data));
	memcpy(g_data + length, "]}", 3U);
}

/* Releases what a page holds, as the caller of the sync does. */
static void
page_release(
	struct ol_page *page)
{
	size_t at;

	for (at = 0U; at < page->count; at++) {
		free(page->items[at].id);
		free(page->items[at].value);
	}
	free(page->items);
	free(page->next);
	free(page->done);
	ol_batch_free(page->extra);
	memset(page, 0, sizeof(*page));
}

/* Fetches one page for ol_sync_run and keeps it until the next one. */
static void
fetch_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct sync_context *sync;

	sync = context;
	page_release(&sync->last);
	sync->env->remote->page(&sync->env->line, &sync->folder, mark, whole, page, outcome);

	/* A page that fails gives nothing. */
	if (outcome->kind != OL_DONE) {
		CHECK(page->items == NULL && page->count == 0U);
		CHECK(page->next == NULL && page->done == NULL && page->extra == NULL);
		return;
	}

	sync->skipped += page->skipped;
	sync->last = *page;
}

/* Syncs one folder once and gives how it ended. */
static unsigned
sync_folder(
	struct mail_env *env,
	const char *folder_id,
	unsigned *skipped)
{
	struct sync_context sync;
	struct ol_outcome outcome;
	char *id;
	unsigned kind;
	int again;
	int error;

	memset(&sync, 0, sizeof(sync));
	memset(&outcome, 0, sizeof(outcome));
	sync.env = env;
	id = strdup(folder_id);
	CHECK(id != NULL);
	sync.folder.id = id;
	error = mb_stream(folder_id, sync.folder.stream);
	CHECK(error == 0);

	again = 0;
	error = ol_sync_run(env->db, NULL, sync.folder.stream, env->remote->scope, fetch_page, &sync, NULL, &again, &outcome);
	CHECK(error == 0);
	kind = outcome.kind;
	ol_outcome_clear(&outcome);
	page_release(&sync.last);
	free(id);
	if (skipped != NULL)
		*skipped = sync.skipped;
	return kind;
}

/* Reads a message of the table; 0 when there is none. */
static int
item_read(
	struct ol_db *db,
	const char *folder_id,
	const char *id,
	struct mb_item *item)
{
	char stream[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	void *value;
	size_t length;
	int gone;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	error = mb_key(stream, id, key);
	CHECK(error == 0);
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(db, key, &value, &length, &gone);
	if (error == ENOENT)
		return 0;
	CHECK(error == 0);
	if (gone) {
		free(value);
		return 0;
	}
	error = mb_item_read(value, length, item);
	CHECK(error == 0);
	free(value);
	return 1;
}

/* Counts the messages a folder shows. */
static size_t
items_live(
	struct ol_db *db,
	const char *folder_id)
{
	char stream[MB_STREAM_ROOM];
	char prefix[32];
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *after;
	void *value;
	size_t length;
	size_t count;
	int gone;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", stream);
	count = 0U;
	after = NULL;
	for (;;) {
		error = ol_db_next(db, prefix, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		CHECK(error == 0);
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;
		value = NULL;
		length = 0U;
		gone = 0;
		error = ol_item_get(db, key, &value, &length, &gone);
		CHECK(error == 0);
		free(value);
		if (!gone)
			count++;
	}
	return count;
}

/* Counts the requests of one method and path since the last reset. */
static int64_t
requests(
	const char *key)
{
	struct mj_value *stats;
	struct mj_value *counts;
	int64_t number;
	int error;

	stats = control_get("/stats");
	counts = ol_json_object(stats, "counts");
	CHECK(counts != NULL);
	number = 0;
	error = ol_json_integer(counts, key, &number);
	if (error != 0)
		number = 0;
	mj_free(stats);
	return number;
}

/* Checks every field of a message that add_message made. */
static void
check_message(
	struct ol_db *db,
	const char *folder_id,
	const char *id,
	int64_t date,
	int read)
{
	struct mb_item item;
	char expected[128];
	int compare;
	int found;

	mb_item_init(&item);
	found = item_read(db, folder_id, id, &item);
	CHECK(found);
	(void)snprintf(expected, sizeof(expected), "subject %s", id);
	CHECK(item.subject != NULL);
	compare = strcmp(item.subject, expected);
	CHECK(compare == 0);
	(void)snprintf(expected, sizeof(expected), "Sender %s", id);
	CHECK(item.from.name != NULL && item.from.address != NULL);
	compare = strcmp(item.from.name, expected);
	CHECK(compare == 0);
	(void)snprintf(expected, sizeof(expected), "%s@example.com", id);
	compare = strcmp(item.from.address, expected);
	CHECK(compare == 0);
	CHECK(item.to_count == 1U && item.cc_count == 1U);
	CHECK(item.to[0].address != NULL && item.cc[0].address != NULL);
	compare = strcmp(item.to[0].address, "to@example.com");
	CHECK(compare == 0);
	compare = strcmp(item.cc[0].address, "cc@example.com");
	CHECK(compare == 0);
	CHECK(item.date == date);
	CHECK(item.read == read);
	CHECK(item.draft == 0);
	CHECK(item.file == 1);
	(void)snprintf(expected, sizeof(expected), "<%s@example.com>", id);
	CHECK(item.message_id != NULL);
	compare = strcmp(item.message_id, expected);
	CHECK(compare == 0);
	(void)snprintf(expected, sizeof(expected), "preview %s", id);
	CHECK(item.preview != NULL);
	compare = strcmp(item.preview, expected);
	CHECK(compare == 0);
	mb_item_clear(&item);
}

/* Two hundred and fifty messages come in three pages and one look at the old ones. */
static void
test_first_copy(void)
{
	struct mail_env env;
	struct snapshot before;
	struct snapshot after;
	char id[16];
	size_t different;
	size_t count;
	int64_t asked;
	unsigned kind;
	int i;

	data_begin("");
	for (i = 0; i < 250; i++) {
		(void)snprintf(id, sizeof(id), "P%03d", i);
		add_message(id, "F-IN", g_now - 60LL * (i + 1), i % 2);
	}
	data_end();
	serve(g_data);
	env_open(&env, "first");

	kind = sync_folder(&env, "F-IN", NULL);
	CHECK(kind == OL_DONE);
	count = items_live(env.db, "F-IN");
	CHECK(count == 250U);
	for (i = 0; i < 250; i++) {
		(void)snprintf(id, sizeof(id), "P%03d", i);
		check_message(env.db, "F-IN", id, g_now - 60LL * (i + 1), i % 2);
	}
	asked = requests("GET /v1.0/me/mailFolders/F-IN/messages/delta");
	CHECK(asked == 3);
	asked = requests("GET /v1.0/me/mailFolders/F-IN/messages");
	CHECK(asked == 1);

	/* The next round asks for the changes alone and changes nothing. */
	control_call("POST", "/reset", "{}", NULL);
	snapshot_prefix(env.db, "i/", &before);
	kind = sync_folder(&env, "F-IN", NULL);
	CHECK(kind == OL_DONE);
	snapshot_prefix(env.db, "i/", &after);
	different = snapshot_differences(&before, &after, NULL, 0U);
	CHECK(different == 0U);
	asked = requests("GET /v1.0/me/mailFolders/F-IN/messages/delta");
	CHECK(asked == 1);
	asked = requests("GET /v1.0/me/mailFolders/F-IN/messages");
	CHECK(asked == 0);
	snapshot_free(&before);
	snapshot_free(&after);
	env_close(&env);
}

/* Opens the session and the table again, as a resident started again does. */
static void
env_reopen(
	struct mail_env *env)
{
	char path[1024];
	unsigned damaged;
	int error;

	session_close(env);
	ol_db_close(env->db);
	(void)snprintf(path, sizeof(path), "%s/data.db", env->directory);
	damaged = 0U;
	error = ol_db_open(path, OL_DB_WRITE, &env->db, &damaged);
	CHECK(error == 0);
	env->line.db = env->db;
	session_open(env);
}

/* Appends count messages, a minute apart, the first the newest; the odd ones are read. */
static void
add_messages(
	const char *prefix,
	const char *folder,
	int count,
	int64_t newest)
{
	char id[32];
	int i;

	for (i = 0; i < count; i++) {
		(void)snprintf(id, sizeof(id), "%s%03d", prefix, i);
		add_message(id, folder, newest - 60LL * i, i % 2);
	}
}

/* Adds one message at the service. */
static void
put_change(
	const char *id,
	const char *folder,
	int64_t date)
{
	char command[1024];
	int written;

	written = snprintf(command, sizeof(command),
			   "{\"op\":\"msg_put\",\"id\":\"%s\",\"folder\":\"%s\",\"subject\":\"subject %s\","
			   "\"date\":%lld,\"read\":false}",
			   id, folder, id, (long long)date);
	CHECK(written > 0 && (size_t)written < sizeof(command));
	change(command);
}

/* Tells whether a folder of the table shows a message. */
static int
has_message(
	struct mail_env *env,
	const char *folder_id,
	const char *id)
{
	struct mb_item item;
	int found;

	mb_item_init(&item);
	found = item_read(env->db, folder_id, id, &item);
	mb_item_clear(&item);
	return found;
}

/* Syncs a folder, which succeeds. */
static void
sync_ok(
	struct mail_env *env,
	const char *folder_id)
{
	unsigned kind;

	kind = sync_folder(env, folder_id, NULL);
	CHECK(kind == OL_DONE);
}

/* Syncs a folder with a plan that fails, in a session of its own; OL_DONE: any failure. */
static void
sync_fails(
	struct mail_env *env,
	const char *plan,
	const char *folder_id,
	unsigned expected)
{
	unsigned kind;

	session_close(env);
	session_open(env);
	control_call("POST", "/plan", plan, NULL);
	kind = sync_folder(env, folder_id, NULL);
	control_call("POST", "/plan", "[]", NULL);
	if (expected == OL_DONE)
		CHECK(kind != OL_DONE);
	else
		CHECK(kind == expected);
	session_close(env);
	session_open(env);
}

/* A change told in part changes that field alone; a message not known is asked for whole. */
static void
test_parts(void)
{
	struct mail_env env;
	struct ol_batch *batch;
	char stream[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	int64_t asked;
	int found;
	int error;

	data_begin("\"partial\":true,");
	add_message("M1", "F-IN", g_now - 100, 0);
	add_message("M2", "F-IN", g_now - 200, 0);
	data_end();
	serve(g_data);
	env_open(&env, "parts");
	sync_ok(&env, "F-IN");

	change("{\"op\":\"msg_patch\",\"id\":\"M1\",\"read\":true}");
	sync_ok(&env, "F-IN");
	check_message(env.db, "F-IN", "M1", g_now - 100, 1);

	/* M2 is taken out of the table, so that the part told of it is not enough. */
	error = mb_stream("F-IN", stream);
	CHECK(error == 0);
	error = mb_key(stream, "M2", key);
	CHECK(error == 0);
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = ol_batch_delete(batch, key);
	CHECK(error == 0);
	error = ol_db_commit(env.db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
	change("{\"op\":\"msg_patch\",\"id\":\"M2\",\"read\":true}");
	control_call("POST", "/reset", "{}", NULL);
	sync_ok(&env, "F-IN");
	asked = requests("GET /v1.0/me/messages/M2");
	CHECK(asked == 1);
	check_message(env.db, "F-IN", "M2", g_now - 200, 1);

	/* A message gone before it is asked for is left out. */
	change("{\"op\":\"set\",\"extra_elements\":[{\"id\":\"GHOST\",\"isRead\":true}]}");
	control_call("POST", "/reset", "{}", NULL);
	sync_ok(&env, "F-IN");
	asked = requests("GET /v1.0/me/messages/GHOST");
	CHECK(asked == 1);
	found = has_message(&env, "F-IN", "GHOST");
	CHECK(!found);
	env_close(&env);
}

/* A moved message leaves one folder and appears in the other, whichever is synced first. */
static void
test_move(void)
{
	struct mail_env env;
	int found;

	data_begin("");
	add_message("M1", "F-IN", g_now - 100, 0);
	add_message("M2", "F-IN", g_now - 200, 0);
	data_end();
	serve(g_data);
	env_open(&env, "move");
	sync_ok(&env, "F-IN");
	sync_ok(&env, "F-AR");

	change("{\"op\":\"msg_move\",\"id\":\"M1\",\"folder\":\"F-AR\"}");
	sync_ok(&env, "F-IN");
	found = has_message(&env, "F-IN", "M1");
	CHECK(!found);
	sync_ok(&env, "F-AR");
	check_message(env.db, "F-AR", "M1", g_now - 100, 0);

	change("{\"op\":\"msg_move\",\"id\":\"M2\",\"folder\":\"F-AR\"}");
	sync_ok(&env, "F-AR");
	sync_ok(&env, "F-IN");
	found = has_message(&env, "F-IN", "M2");
	CHECK(!found);
	check_message(env.db, "F-AR", "M2", g_now - 200, 0);

	change("{\"op\":\"msg_remove\",\"id\":\"M1\"}");
	sync_ok(&env, "F-AR");
	found = has_message(&env, "F-AR", "M1");
	CHECK(!found);
	env_close(&env);
}

/* An element that cannot be read is passed over alone; an id told twice is one item. */
static void
test_odd_elements(void)
{
	static char settings[2048];
	static char long_id[1001];
	struct mail_env env;
	struct mb_item item;
	unsigned skipped;
	unsigned kind;
	size_t count;
	int found;
	int written;

	memset(long_id, 'a', sizeof(long_id) - 1U);
	written = snprintf(settings, sizeof(settings),
			   "\"extra_elements\":[{\"subject\":\"x\"},{\"id\":\"BAD5\",\"subject\":5},"
			   "{\"id\":\"%s\",\"subject\":\"long\",\"receivedDateTime\":\"2027-01-01T00:00:00Z\"},"
			   "{\"id\":\"DUP\",\"isRead\":true}],",
			   long_id);
	CHECK(written > 0 && (size_t)written < sizeof(settings));
	data_begin(settings);
	add_messages("N", "F-IN", 3, g_now - 100);
	add_message("DUP", "F-IN", g_now - 1000, 0);
	data_end();
	serve(g_data);
	env_open(&env, "odd");

	kind = sync_folder(&env, "F-IN", &skipped);
	CHECK(kind == OL_DONE);
	CHECK(skipped == 3U);
	count = items_live(env.db, "F-IN");
	CHECK(count == 4U);
	mb_item_init(&item);
	found = item_read(env.db, "F-IN", "DUP", &item);
	CHECK(found);
	CHECK(item.subject != NULL);
	written = strcmp(item.subject, "subject DUP");
	CHECK(written == 0);
	CHECK(item.read == 1);
	mb_item_clear(&item);
	env_close(&env);
}

/* A round that fails on the second page keeps the first, and goes on from it. */
static void
test_resume(void)
{
	struct mail_env env;
	size_t count;
	int64_t asked;
	int found;

	data_begin("");
	add_messages("P", "F-IN", 250, g_now - 60);
	data_end();
	serve(g_data);
	env_open(&env, "resume");
	sync_fails(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"/messages/delta$\",\"from\":2,\"count\":null},"
		   "\"do\":{\"status\":500,\"reason\":\"generalException\"}}]", "F-IN", OL_SERVER);
	count = items_live(env.db, "F-IN");
	CHECK(count == 100U);

	env_reopen(&env);
	put_change("NEW", "F-IN", g_now - 1);
	control_call("POST", "/reset", "{}", NULL);
	sync_ok(&env, "F-IN");
	asked = requests("GET /v1.0/me/mailFolders/F-IN/messages/delta");
	CHECK(asked == 2);
	count = items_live(env.db, "F-IN");
	CHECK(count == 250U);
	sync_ok(&env, "F-IN");
	count = items_live(env.db, "F-IN");
	CHECK(count == 251U);
	found = has_message(&env, "F-IN", "NEW");
	CHECK(found);
	env_close(&env);
}

/* A mark the service no longer takes means reading all again, without losing sight of any. */
static void
test_expired(void)
{
	struct mail_env env;
	size_t count;
	int found;

	data_begin("");
	add_messages("P", "F-IN", 250, g_now - 60);
	data_end();
	serve(g_data);
	env_open(&env, "expired");
	sync_ok(&env, "F-IN");

	/* The whole reading fails on its second page: the old items all stay. */
	change("{\"op\":\"msg_remove\",\"id\":\"P010\"}");
	change("{\"op\":\"expire_marks\"}");
	sync_fails(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"/messages/delta$\",\"from\":3,\"count\":null},"
		   "\"do\":{\"status\":500,\"reason\":\"generalException\"}}]", "F-IN", OL_SERVER);
	count = items_live(env.db, "F-IN");
	CHECK(count == 250U);
	sync_ok(&env, "F-IN");
	count = items_live(env.db, "F-IN");
	CHECK(count == 249U);
	found = has_message(&env, "F-IN", "P010");
	CHECK(!found);

	/* A mark gone in one round is read again within it. */
	change("{\"op\":\"msg_remove\",\"id\":\"P011\"}");
	change("{\"op\":\"expire_marks\"}");
	sync_ok(&env, "F-IN");
	count = items_live(env.db, "F-IN");
	CHECK(count == 248U);
	env_close(&env);
}

/* Messages older than the first listing are followed by the newest fifty, every half hour. */
static void
test_old_messages(void)
{
	struct mail_env env;
	int64_t asked;
	size_t count;
	int found;

	data_begin("");
	add_messages("O", "F-IN", 10, g_now - 200LL * 86400LL);
	data_end();
	serve(g_data);
	env_open(&env, "old");
	sync_ok(&env, "F-IN");
	count = items_live(env.db, "F-IN");
	CHECK(count == 10U);

	change("{\"op\":\"msg_remove\",\"id\":\"O003\"}");
	g_now += 10LL * 60LL;
	control_call("POST", "/reset", "{}", NULL);
	sync_ok(&env, "F-IN");
	asked = requests("GET /v1.0/me/mailFolders/F-IN/messages");
	CHECK(asked == 0);
	count = items_live(env.db, "F-IN");
	CHECK(count == 10U);

	g_now += 21LL * 60LL;
	control_call("POST", "/reset", "{}", NULL);
	sync_ok(&env, "F-IN");
	asked = requests("GET /v1.0/me/mailFolders/F-IN/messages");
	CHECK(asked == 1);
	count = items_live(env.db, "F-IN");
	CHECK(count == 9U);
	found = has_message(&env, "F-IN", "O003");
	CHECK(!found);
	env_close(&env);
}

/* Old messages pushed out of the newest fifty stay; one gone from within them does not. */
static void
test_many_old(void)
{
	struct mail_env env;
	char id[32];
	size_t count;
	int found;
	int i;

	data_begin("");
	add_messages("O", "F-IN", 60, g_now - 200LL * 86400LL);
	data_end();
	serve(g_data);
	env_open(&env, "manyold");
	sync_ok(&env, "F-IN");
	count = items_live(env.db, "F-IN");
	CHECK(count == 50U);

	for (i = 0; i < 5; i++) {
		(void)snprintf(id, sizeof(id), "R%d", i);
		put_change(id, "F-IN", g_now - 10 - i);
	}
	g_now += 31LL * 60LL;
	sync_ok(&env, "F-IN");
	count = items_live(env.db, "F-IN");
	CHECK(count == 55U);
	found = has_message(&env, "F-IN", "O049");
	CHECK(found);

	/* O010 is still among the fifty asked for, which now reach O045 alone. */
	change("{\"op\":\"msg_remove\",\"id\":\"O010\"}");
	g_now += 31LL * 60LL;
	sync_ok(&env, "F-IN");
	found = has_message(&env, "F-IN", "O010");
	CHECK(!found);
	found = has_message(&env, "F-IN", "O049");
	CHECK(found);
	count = items_live(env.db, "F-IN");
	CHECK(count == 54U);
	env_close(&env);
}

/* A link to another place, or none, changes neither the mark nor the table. */
static void
test_bad_links(void)
{
	struct mail_env env;
	struct snapshot before;
	struct snapshot after;
	size_t different;
	unsigned kind;
	int found;

	data_begin("");
	add_messages("P", "F-IN", 5, g_now - 60);
	data_end();
	serve(g_data);
	env_open(&env, "links");
	sync_ok(&env, "F-IN");

	put_change("NEW", "F-IN", g_now - 1);
	change("{\"op\":\"set\",\"bad_delta\":\"https://127.0.0.1:1/v1.0/x\"}");
	snapshot_take(env.db, &before);
	kind = sync_folder(&env, "F-IN", NULL);
	CHECK(kind == OL_BROKEN);
	change("{\"op\":\"set\",\"bad_delta\":null,\"no_link\":true}");
	kind = sync_folder(&env, "F-IN", NULL);
	CHECK(kind == OL_BROKEN);
	snapshot_take(env.db, &after);
	different = snapshot_differences(&before, &after, NULL, 0U);
	CHECK(different == 0U);
	snapshot_free(&before);
	snapshot_free(&after);

	change("{\"op\":\"set\",\"no_link\":false}");
	sync_ok(&env, "F-IN");
	found = has_message(&env, "F-IN", "NEW");
	CHECK(found);
	env_close(&env);
}

/* A look at the old ones that fails: the first reading fails, a round of changes waits. */
static void
test_old_look_fails(void)
{
	struct mail_env env;
	const char *plan;
	int64_t asked;
	size_t count;

	plan = "[{\"when\":{\"method\":\"GET\",\"path\":\"/messages$\",\"count\":null},"
	       "\"do\":{\"status\":500,\"reason\":\"generalException\"}}]";
	data_begin("");
	add_messages("O", "F-IN", 5, g_now - 200LL * 86400LL);
	data_end();
	serve(g_data);
	env_open(&env, "oldfails");
	sync_fails(&env, plan, "F-IN", OL_SERVER);
	count = items_live(env.db, "F-IN");
	CHECK(count == 0U);
	sync_ok(&env, "F-IN");
	count = items_live(env.db, "F-IN");
	CHECK(count == 5U);

	change("{\"op\":\"msg_remove\",\"id\":\"O001\"}");
	g_now += 31LL * 60LL;
	control_call("POST", "/plan", plan, NULL);
	sync_ok(&env, "F-IN");
	control_call("POST", "/plan", "[]", NULL);
	count = items_live(env.db, "F-IN");
	CHECK(count == 5U);

	/* The time of the last look did not move, so the next round looks. */
	env_reopen(&env);
	control_call("POST", "/reset", "{}", NULL);
	sync_ok(&env, "F-IN");
	asked = requests("GET /v1.0/me/mailFolders/F-IN/messages");
	CHECK(asked == 1);
	count = items_live(env.db, "F-IN");
	CHECK(count == 4U);
	env_close(&env);
}

/* Takes one message's body into a file and gives how it ended. */
static unsigned
body_call(
	struct mail_env *env,
	const char *id,
	int output)
{
	struct ol_outcome outcome;
	unsigned kind;

	memset(&outcome, 0, sizeof(outcome));
	env->remote->body(&env->line, id, output, &outcome);
	kind = outcome.kind;
	ol_outcome_clear(&outcome);
	return kind;
}

/* Checks that a file holds the first size bytes of the fake's pattern. */
static void
check_body(
	int output,
	size_t size)
{
	struct stat about;
	unsigned char *bytes;
	size_t done;
	size_t at;
	ssize_t got;
	int status;

	status = fstat(output, &about);
	CHECK(status == 0);
	CHECK((size_t)about.st_size == size);
	bytes = malloc(size + 1U);
	CHECK(bytes != NULL);
	done = 0U;
	while (done < size) {
		got = pread(output, bytes + done, size - done, (off_t)done);
		CHECK(got > 0);
		done += (size_t)got;
	}
	for (at = 0U; at < size; at++)
		CHECK(bytes[at] == (unsigned char)((at * 7U) & 0xffU));
	free(bytes);
}

/* Makes an empty file in the account's directory. */
static int
scratch_file(
	const struct mail_env *env,
	const char *name)
{
	char path[1024];
	int fd;

	(void)snprintf(path, sizeof(path), "%s/%s", env->directory, name);
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	CHECK(fd >= 0);
	return fd;
}

/* Searches into a batch the caller keeps. */
static unsigned
search_call(
	struct mail_env *env,
	const char *text,
	int64_t serial,
	struct ol_batch **batch,
	int *more)
{
	struct ol_outcome outcome;
	unsigned kind;
	int error;

	error = ol_batch_new(batch);
	CHECK(error == 0);
	memset(&outcome, 0, sizeof(outcome));
	*more = -1;
	env->remote->search(&env->line, text, serial, *batch, more, &outcome);
	kind = outcome.kind;
	ol_outcome_clear(&outcome);
	return kind;
}

/* Counts the results of one serial. */
static size_t
found_count(
	struct ol_db *db,
	const char *serial)
{
	char prefix[64];

	(void)snprintf(prefix, sizeof(prefix), "k/found/%s/", serial);
	return ol_db_count(db, prefix);
}

/* A body goes to the file as it is, and a shorter one leaves no tail. */
static void
test_bodies(void)
{
	static char element[512];
	struct mail_env env;
	unsigned kind;
	int64_t asked;
	int output;
	int closed;
	int read_only;
	char path[1024];

	data_begin("");
	(void)snprintf(element, sizeof(element),
		       "{\"id\":\"BIG\",\"folder\":\"F-IN\",\"raw_size\":3145728}");
	append_element(g_data, sizeof(g_data), element);
	append_element(g_data, sizeof(g_data), "{\"id\":\"SMALL\",\"folder\":\"F-IN\",\"raw_size\":200}");
	append_element(g_data, sizeof(g_data), "{\"id\":\"a+b/c=d\",\"folder\":\"F-IN\",\"raw_size\":300}");
	append_element(g_data, sizeof(g_data), "{\"id\":\"HUGE\",\"folder\":\"F-IN\",\"claim_size\":268435457}");
	data_end();
	serve(g_data);
	env_open(&env, "bodies");
	output = scratch_file(&env, "body");

	kind = body_call(&env, "BIG", output);
	CHECK(kind == OL_DONE);
	check_body(output, 3145728U);
	kind = body_call(&env, "SMALL", output);
	CHECK(kind == OL_DONE);
	check_body(output, 200U);

	kind = body_call(&env, "NOPE", output);
	CHECK(kind == OL_MISSING);
	kind = body_call(&env, "a+b/c=d", output);
	CHECK(kind == OL_DONE);
	check_body(output, 300U);

	/* A body longer than the limit, and one cut short on every try. */
	kind = body_call(&env, "HUGE", output);
	CHECK(kind == OL_BROKEN);
	session_close(&env);
	session_open(&env);
	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"value$\",\"count\":null},"
		     "\"do\":{\"cut_body\":true}}]", NULL);
	kind = body_call(&env, "BIG", output);
	control_call("POST", "/plan", "[]", NULL);
	CHECK(kind == OL_BROKEN);

	/* Busy once, then there. */
	session_close(&env);
	session_open(&env);
	control_call("POST", "/reset", "{}", NULL);
	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"value$\",\"count\":1},"
		     "\"do\":{\"status\":503,\"reason\":\"serviceNotAvailable\",\"retry_after\":0}}]", NULL);
	kind = body_call(&env, "SMALL", output);
	control_call("POST", "/plan", "[]", NULL);
	CHECK(kind == OL_DONE);
	check_body(output, 200U);
	asked = requests("GET /v1.0/me/messages/SMALL/$value");
	CHECK(asked == 2);

	/* A file that cannot be written. */
	(void)snprintf(path, sizeof(path), "%s/body", env.directory);
	read_only = open(path, O_RDONLY);
	CHECK(read_only >= 0);
	kind = body_call(&env, "BIG", read_only);
	CHECK(kind == OL_FAILED);

	closed = close(read_only);
	CHECK(closed == 0);
	closed = close(output);
	CHECK(closed == 0);
	env_close(&env);
}

/* A search puts what the service finds under its serial. */
static void
test_search(void)
{
	static char element[1024];
	struct mail_env env;
	struct ol_batch *batch;
	struct mb_item item;
	char key[OL_DB_KEY_MAX + 1U];
	char stream[MB_STREAM_ROOM];
	char id[32];
	char expected[OL_DB_KEY_MAX + 32U];
	void *value;
	size_t length;
	size_t count;
	int64_t asked;
	unsigned kind;
	int compare;
	int more;
	int error;
	int i;

	data_begin("");
	add_message("S1", "F-IN", g_now - 100, 0);
	add_message("S2", "F-IN", g_now - 200, 0);
	add_message("S3", "F-IN", g_now - 300, 0);
	append_element(g_data, sizeof(g_data), "{\"id\":\"HIT1\",\"folder\":\"F-IN\",\"subject\":\"invoice may\","
		       "\"from\":[\"Shop\",\"shop@example.com\"],\"date\":1700000000}");
	append_element(g_data, sizeof(g_data), "{\"id\":\"HIT2\",\"folder\":\"F-AR\",\"subject\":\"May INVOICE\","
		       "\"from\":[\"Shop\",\"shop@example.com\"],\"date\":1700000100}");
	for (i = 0; i < 60; i++) {
		(void)snprintf(element, sizeof(element),
			       "{\"id\":\"MANY%02d\",\"folder\":\"F-IN\",\"subject\":\"many\",\"date\":%d}", i, 1700000000 + i);
		append_element(g_data, sizeof(g_data), element);
	}
	append_element(g_data, sizeof(g_data), "{\"id\":\"QUOTE\",\"folder\":\"F-IN\","
		       "\"subject\":\"say \\\"hi\\\" \\\\ \u6771\u4eac\",\"date\":1700000000}");
	append_element(g_data, sizeof(g_data), "{\"id\":\"PLAIN\",\"folder\":\"F-IN\",\"subject\":\"say hi \u6771\u4eac\",\"date\":1700000000}");
	append_element(g_data, sizeof(g_data), "{\"id\":\"NOPAR\",\"folder\":\"\",\"subject\":\"elsewhere\",\"date\":1700000000}");
	append_element(g_data, sizeof(g_data), "{\"id\":\"OTHER\",\"folder\":\"F-UNKNOWN\",\"subject\":\"elsewhere\",\"date\":1700000000}");
	data_end();
	serve(g_data);
	env_open(&env, "search");

	kind = search_call(&env, "invoice may", 7, &batch, &more);
	CHECK(kind == OL_DONE);
	CHECK(more == 0);
	error = ol_db_commit(env.db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
	count = found_count(env.db, "7");
	CHECK(count == 2U);
	for (i = 1; i <= 2; i++) {
		(void)snprintf(id, sizeof(id), "HIT%d", i);
		error = mb_stream(i == 1 ? "F-IN" : "F-AR", stream);
		CHECK(error == 0);
		error = mb_key(stream, id, key);
		CHECK(error == 0);
		(void)snprintf(expected, sizeof(expected), "k/found/7/%s", key);
		value = NULL;
		length = 0U;
		error = ol_db_get(env.db, expected, &value, &length);
		CHECK(error == 0);
		mb_item_init(&item);
		error = mb_item_read(value, length, &item);
		CHECK(error == 0);
		free(value);
		CHECK(item.subject != NULL && item.from.address != NULL);
		compare = strcmp(item.subject, i == 1 ? "invoice may" : "May INVOICE");
		CHECK(compare == 0);
		compare = strcmp(item.from.address, "shop@example.com");
		CHECK(compare == 0);
		CHECK(item.date == 1700000000 + 100 * (i - 1));
		mb_item_clear(&item);
	}

	/* More than fifty: the first fifty, and word that there are others. */
	control_call("POST", "/reset", "{}", NULL);
	kind = search_call(&env, "many", 8, &batch, &more);
	CHECK(kind == OL_DONE);
	CHECK(more == 1);
	error = ol_db_commit(env.db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
	count = found_count(env.db, "8");
	CHECK(count == 50U);
	asked = requests("GET /v1.0/me/messages");
	CHECK(asked == 1);

	/* Quotes, backslashes and other letters reach the service as they are. */
	kind = search_call(&env, "say \"hi\" \\ \xe6\x9d\xb1\xe4\xba\xac", 9, &batch, &more);
	CHECK(kind == OL_DONE);
	error = ol_db_commit(env.db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
	count = found_count(env.db, "9");
	CHECK(count == 1U);

	/* Nothing to look for sends no request. */
	control_call("POST", "/reset", "{}", NULL);
	kind = search_call(&env, "", 10, &batch, &more);
	CHECK(kind == OL_REFUSED);
	ol_batch_free(batch);
	kind = search_call(&env, "   ", 10, &batch, &more);
	CHECK(kind == OL_REFUSED);
	ol_batch_free(batch);
	asked = requests("GET /v1.0/me/messages");
	CHECK(asked == 0);

	/* A result without a folder is passed over; one in an unknown folder is kept. */
	kind = search_call(&env, "elsewhere", 11, &batch, &more);
	CHECK(kind == OL_DONE);
	error = ol_db_commit(env.db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
	count = found_count(env.db, "11");
	CHECK(count == 1U);
	error = mb_stream("F-UNKNOWN", stream);
	CHECK(error == 0);
	error = mb_key(stream, "OTHER", key);
	CHECK(error == 0);
	(void)snprintf(expected, sizeof(expected), "k/found/11/%s", key);
	value = NULL;
	length = 0U;
	error = ol_db_get(env.db, expected, &value, &length);
	CHECK(error == 0);
	free(value);
	env_close(&env);
}

/* Three folders, one of them the trash, and three messages. */
#define WRITE_FOLDERS \
	"{\"id\":\"F-IN\",\"name\":\"Inbox\",\"well_known\":\"inbox\",\"parent\":null,\"unread\":2}," \
	"{\"id\":\"F-AR\",\"name\":\"Archive\",\"well_known\":\"archive\",\"parent\":null,\"unread\":0}," \
	"{\"id\":\"F-TR\",\"name\":\"Deleted Items\",\"well_known\":\"deleteditems\",\"parent\":null,\"unread\":0}"

#define WRITE_MAILBOX(settings) \
	"{" settings "\"folders\":[" WRITE_FOLDERS "],\"messages\":[" \
	"{\"id\":\"M1\",\"folder\":\"F-IN\",\"subject\":\"one\",\"date\":1700000000}," \
	"{\"id\":\"M2\",\"folder\":\"F-IN\",\"subject\":\"two\",\"date\":1700000001}," \
	"{\"id\":\"M3\",\"folder\":\"F-TR\",\"subject\":\"three\",\"date\":1700000002}]}"

/* Opens an account on a mailbox and copies its folders. */
static void
writes_open(
	struct mail_env *env,
	const char *name,
	const char *data)
{
	load_example(env, name, data);
	control_call("POST", "/reset", "{}", NULL);
}

/* Marks a message and gives how it ended, with its word. */
static unsigned
write_read(
	struct mail_env *env,
	const char *folder_id,
	const char *id,
	int read,
	char *word,
	size_t room)
{
	struct ol_outcome outcome;
	char stream[MB_STREAM_ROOM];
	unsigned kind;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	memset(&outcome, 0, sizeof(outcome));
	env->remote->read(&env->line, stream, id, read, &outcome);
	kind = outcome.kind;
	if (word != NULL)
		(void)snprintf(word, room, "%s", outcome.word);
	ol_outcome_clear(&outcome);
	return kind;
}

/* Moves a message into a folder of the table. */
static unsigned
write_move(
	struct mail_env *env,
	const char *folder_id,
	const char *id,
	const char *to_id,
	char **new_id)
{
	const struct mb_folder *to;
	struct mb_folder *folders;
	struct mb_folder gone;
	struct ol_outcome outcome;
	char stream[MB_STREAM_ROOM];
	size_t count;
	unsigned kind;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	folders = NULL;
	count = 0U;
	error = mb_folders_read(env->db, &folders, &count);
	CHECK(error == 0);
	to = find_folder(folders, count, to_id);
	if (to == NULL) {
		memset(&gone, 0, sizeof(gone));
		gone.id = (char *)to_id;
		to = &gone;
	}
	memset(&outcome, 0, sizeof(outcome));
	*new_id = NULL;
	env->remote->move(&env->line, stream, id, to, new_id, &outcome);
	kind = outcome.kind;
	ol_outcome_clear(&outcome);
	mb_folders_free(folders, count);
	return kind;
}

/* Removes a message for good. */
static unsigned
write_remove(
	struct mail_env *env,
	const char *folder_id,
	const char *id)
{
	struct ol_outcome outcome;
	char stream[MB_STREAM_ROOM];
	unsigned kind;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	memset(&outcome, 0, sizeof(outcome));
	env->remote->remove(&env->line, stream, id, &outcome);
	kind = outcome.kind;
	ol_outcome_clear(&outcome);
	return kind;
}

/* Asks which folder a message is in. */
static unsigned
write_where(
	struct mail_env *env,
	const char *folder_id,
	const char *id,
	char now[MB_STREAM_ROOM])
{
	struct ol_outcome outcome;
	char stream[MB_STREAM_ROOM];
	unsigned kind;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	memset(&outcome, 0, sizeof(outcome));
	env->remote->where(&env->line, stream, id, now, &outcome);
	kind = outcome.kind;
	ol_outcome_clear(&outcome);
	return kind;
}

/* The folder the service has a message in; NULL: not there. */
static const char *
server_folder(
	struct mj_value *data,
	const char *id)
{
	struct mj_value *element;
	const char *text;
	int compare;

	for (element = ol_json_array(data, "messages")->child; element != NULL; element = element->next) {
		text = ol_json_text(element, "id");
		compare = strcmp(text, id);
		if (compare == 0)
			return ol_json_text(element, "folder");
	}
	return NULL;
}

/* Whether the service has a message as read. */
static int
server_read(
	struct mj_value *data,
	const char *id)
{
	struct mj_value *element;
	const char *text;
	int compare;
	int read;
	int error;

	for (element = ol_json_array(data, "messages")->child; element != NULL; element = element->next) {
		text = ol_json_text(element, "id");
		compare = strcmp(text, id);
		if (compare != 0)
			continue;
		read = 0;
		error = ol_json_boolean(element, "read", &read);
		CHECK(error == 0);
		return read;
	}
	CHECK(0);
	return 0;
}

/* Whether the service removed a message that was in folder. */
static int
deleted_from(
	struct mj_value *data,
	const char *id,
	const char *folder)
{
	struct mj_value *element;
	const char *text;
	int compare;

	for (element = ol_json_array(data, "deleted")->child; element != NULL; element = element->next) {
		text = ol_json_text(element, "id");
		compare = strcmp(text, id);
		if (compare != 0)
			continue;
		text = ol_json_text(element, "folder");
		compare = strcmp(text, folder);
		return compare == 0;
	}
	return 0;
}

/*
 * The at-th write the service got, with the immutable ids asked for: no body
 * when key is NULL, else a JSON object whose key is value (true or false as
 * words).
 */
static void
check_write(
	struct mj_value *data,
	size_t at,
	const char *method,
	const char *path,
	const char *key,
	const char *value)
{
	struct mj_value *element;
	struct mj_value *said;
	const char *text;
	size_t i;
	int immutable;
	int truth;
	int compare;
	int error;

	element = ol_json_array(data, "writes")->child;
	for (i = 0U; i < at && element != NULL; i++)
		element = element->next;
	CHECK(element != NULL);
	text = ol_json_text(element, "method");
	compare = strcmp(text, method);
	CHECK(compare == 0);
	text = ol_json_text(element, "path");
	compare = strcmp(text, path);
	CHECK(compare == 0);
	text = ol_json_text(element, "body");
	if (key == NULL) {
		CHECK(text[0] == '\0');
	} else {
		said = NULL;
		error = ol_json_parse(text, strlen(text), &said);
		CHECK(error == 0);
		compare = strcmp(value, "true");
		if (compare == 0 || strcmp(value, "false") == 0) {
			truth = -1;
			error = ol_json_boolean(said, key, &truth);
			CHECK(error == 0 && truth == (compare == 0));
		} else {
			text = ol_json_text(said, key);
			CHECK(text != NULL && strcmp(text, value) == 0);
		}
		mj_free(said);
		text = ol_json_text(element, "type");
		compare = strcmp(text, "application/json");
		CHECK(compare == 0);
	}
	immutable = 0;
	error = ol_json_boolean(element, "immutable", &immutable);
	CHECK(error == 0 && immutable == 1);
}

/* The service has the message in folder. */
static void
check_folder_of(
	const char *id,
	const char *folder)
{
	struct mj_value *data;
	const char *now;
	int compare;

	data = control_get("/data");
	now = server_folder(data, id);
	CHECK(now != NULL);
	compare = strcmp(now, folder);
	CHECK(compare == 0);
	mj_free(data);
}

/* Each change is one request of the documented form. */
static void
test_writes(void)
{
	struct mail_env env;
	struct mj_value *data;
	char now[MB_STREAM_ROOM];
	char expected[MB_STREAM_ROOM];
	char *new_id;
	const char *folder;
	unsigned kind;
	int read;
	int compare;
	int error;

	writes_open(&env, "writes", WRITE_MAILBOX(""));
	kind = write_read(&env, "F-IN", "M1", 1, NULL, 0U);
	CHECK(kind == OL_DONE);
	kind = write_move(&env, "F-IN", "M2", "F-AR", &new_id);
	CHECK(kind == OL_DONE);
	CHECK(new_id == NULL);
	kind = write_remove(&env, "F-TR", "M3");
	CHECK(kind == OL_DONE);
	kind = write_where(&env, "F-IN", "M2", now);
	CHECK(kind == OL_DONE);
	error = mb_stream("F-AR", expected);
	CHECK(error == 0);
	compare = strcmp(now, expected);
	CHECK(compare == 0);

	data = control_get("/data");
	read = server_read(data, "M1");
	CHECK(read == 1);
	folder = server_folder(data, "M2");
	compare = strcmp(folder, "F-AR");
	CHECK(compare == 0);
	folder = server_folder(data, "M3");
	CHECK(folder == NULL);
	read = deleted_from(data, "M3", "F-TR");
	CHECK(read == 1);
	check_write(data, 0U, "PATCH", "/v1.0/me/messages/M1", "isRead", "true");
	check_write(data, 1U, "POST", "/v1.0/me/messages/M2/move", "destinationId", "F-AR");
	check_write(data, 2U, "POST", "/v1.0/me/messages/M3/permanentDelete", NULL, NULL);
	mj_free(data);

	/* Unread again. */
	kind = write_read(&env, "F-IN", "M1", 0, NULL, 0U);
	CHECK(kind == OL_DONE);
	data = control_get("/data");
	read = server_read(data, "M1");
	CHECK(read == 0);
	check_write(data, 3U, "PATCH", "/v1.0/me/messages/M1", "isRead", "false");
	mj_free(data);
	env_close(&env);
}

/* A missing message is missing; other refusals keep their class. */
static void
test_write_refusals(void)
{
	struct mail_env env;
	struct mj_value *data;
	char now[MB_STREAM_ROOM];
	char word[65];
	char *new_id;
	const char *folder;
	int64_t asked;
	unsigned kind;
	int compare;

	writes_open(&env, "refusals", WRITE_MAILBOX(""));
	kind = write_read(&env, "F-IN", "GONE", 1, NULL, 0U);
	CHECK(kind == OL_MISSING);
	kind = write_move(&env, "F-IN", "GONE", "F-AR", &new_id);
	CHECK(kind == OL_MISSING);
	kind = write_remove(&env, "F-TR", "GONE");
	CHECK(kind == OL_MISSING);
	kind = write_where(&env, "F-IN", "GONE", now);
	CHECK(kind == OL_MISSING);
	CHECK(now[0] == '\0');
	kind = write_move(&env, "F-IN", "M1", "F-NONE", &new_id);
	CHECK(kind == OL_MISSING);
	CHECK(new_id == NULL);

	control_call("POST", "/reset", "{}", NULL);
	control_call("POST", "/plan",
		     "[{\"when\":{\"method\":\"PATCH\",\"path\":\"/M1$\"},\"do\":{\"status\":409,\"reason\":\"ErrorIrresolvableConflict\"}},"
		     "{\"when\":{\"method\":\"POST\",\"path\":\"/M3/permanentDelete$\"},\"do\":{\"status\":400,\"reason\":\"ErrorInvalidRequest\"}}]",
		     NULL);
	kind = write_read(&env, "F-IN", "M1", 1, word, sizeof(word));
	CHECK(kind == OL_CONFLICT);
	compare = strcmp(word, "refused");
	CHECK(compare == 0);
	kind = write_remove(&env, "F-TR", "M3");
	CHECK(kind == OL_REFUSED);
	asked = requests("DELETE /v1.0/me/messages/M3");
	CHECK(asked == 0);
	control_call("POST", "/plan", "[]", NULL);
	data = control_get("/data");
	folder = server_folder(data, "M3");
	CHECK(folder != NULL);
	mj_free(data);
	env_close(&env);
}

/* An account without permanentDelete is deleted the plain way. */
static void
test_write_fallback(void)
{
	static const char *const plans[] = {
		NULL,
		"[{\"when\":{\"method\":\"POST\",\"path\":\"/permanentDelete$\"},\"do\":{\"status\":405,\"reason\":\"ErrorInvalidRequest\"}}]",
		"[{\"when\":{\"method\":\"POST\",\"path\":\"/permanentDelete$\"},\"do\":{\"status\":501,\"reason\":\"notImplemented\"}}]"
	};
	struct mail_env env;
	struct mj_value *data;
	char name[32];
	int64_t asked;
	unsigned kind;
	int found;
	size_t at;

	for (at = 0U; at < sizeof(plans) / sizeof(plans[0]); at++) {
		(void)snprintf(name, sizeof(name), "fallback%zu", at);
		if (plans[at] == NULL) {
			writes_open(&env, name, WRITE_MAILBOX("\"no_permanent\":true,"));
		} else {
			writes_open(&env, name, WRITE_MAILBOX(""));
			control_call("POST", "/plan", plans[at], NULL);
		}
		kind = write_remove(&env, "F-TR", "M3");
		CHECK(kind == OL_DONE);
		asked = requests("DELETE /v1.0/me/messages/M3");
		CHECK(asked == 1);
		data = control_get("/data");
		found = deleted_from(data, "M3", "F-TR");
		CHECK(found == 1);
		mj_free(data);
		env_close(&env);
	}
}

/*
 * Large answers, a new id, and a cut answer: after a cut move the message is
 * still found by its id, in the folder it went to.
 */
static void
test_write_answers(void)
{
	struct mail_env env;
	char now[MB_STREAM_ROOM];
	char expected[MB_STREAM_ROOM];
	char *new_id;
	unsigned kind;
	int compare;
	int error;

	/* Twenty megabytes of message in the answers. */
	writes_open(&env, "fat", WRITE_MAILBOX("\"fat_body\":20971520,"));
	kind = write_read(&env, "F-IN", "M1", 1, NULL, 0U);
	CHECK(kind == OL_DONE);
	kind = write_move(&env, "F-IN", "M2", "F-AR", &new_id);
	CHECK(kind == OL_DONE);
	CHECK(new_id == NULL);
	env_close(&env);

	/* A move that gives another id says it. */
	writes_open(&env, "newids", WRITE_MAILBOX("\"new_ids\":true,"));
	kind = write_move(&env, "F-IN", "M2", "F-AR", &new_id);
	CHECK(kind == OL_DONE);
	CHECK(new_id != NULL);
	compare = strcmp(new_id, "M2x");
	CHECK(compare == 0);
	free(new_id);
	env_close(&env);

	/* The answer cut after the service did it: not known, and found again. */
	writes_open(&env, "cut", WRITE_MAILBOX(""));
	control_call("POST", "/plan",
		     "[{\"when\":{\"method\":\"POST\",\"path\":\"/move$\"},\"do\":{\"cut_after\":true}},"
		     "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"cut_after\":true}}]", NULL);
	kind = write_move(&env, "F-IN", "M2", "F-AR", &new_id);
	CHECK(kind == OL_UNKNOWN);
	CHECK(new_id == NULL);
	kind = write_read(&env, "F-IN", "M1", 1, NULL, 0U);
	CHECK(kind == OL_UNKNOWN);
	control_call("POST", "/plan", "[]", NULL);
	kind = write_where(&env, "F-IN", "M2", now);
	CHECK(kind == OL_DONE);
	error = mb_stream("F-AR", expected);
	CHECK(error == 0);
	compare = strcmp(now, expected);
	CHECK(compare == 0);
	check_folder_of("M2", "F-AR");
	env_close(&env);
}

/* Folder ids and message ids with signs that a URL and JSON must carry. */
static void
test_write_names(void)
{
	struct mail_env env;
	struct mj_value *data;
	char now[MB_STREAM_ROOM];
	char expected[MB_STREAM_ROOM];
	char *new_id;
	unsigned kind;
	int read;
	int compare;
	int error;

	writes_open(&env, "names",
		    "{\"folders\":[" WRITE_FOLDERS ","
		    "{\"id\":\"F-\\\"q/+\xe6\x9d\xb1\",\"name\":\"Odd\",\"well_known\":null,\"parent\":null,\"unread\":0}],"
		    "\"messages\":[{\"id\":\"a/b+c=\",\"folder\":\"F-IN\",\"subject\":\"odd\",\"date\":1700000000},"
		    "{\"id\":\"a\",\"folder\":\"F-IN\",\"subject\":\"other\",\"date\":1700000000}]}");
	kind = write_read(&env, "F-IN", "a/b+c=", 1, NULL, 0U);
	CHECK(kind == OL_DONE);
	kind = write_move(&env, "F-IN", "a/b+c=", "F-\"q/+\xe6\x9d\xb1", &new_id);
	CHECK(kind == OL_DONE);
	CHECK(new_id == NULL);
	data = control_get("/data");
	read = server_read(data, "a/b+c=");
	CHECK(read == 1);
	read = server_read(data, "a");
	CHECK(read == 0);
	mj_free(data);
	check_folder_of("a/b+c=", "F-\"q/+\xe6\x9d\xb1");
	kind = write_where(&env, "F-IN", "a/b+c=", now);
	CHECK(kind == OL_DONE);
	error = mb_stream("F-\"q/+\xe6\x9d\xb1", expected);
	CHECK(error == 0);
	compare = strcmp(now, expected);
	CHECK(compare == 0);
	env_close(&env);
}
