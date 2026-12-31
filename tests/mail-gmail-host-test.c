/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Mail's Gmail adapter (mailsync/gmail*.c) with libonline,
 * accountd-fake and tests/online-fake/{server.py,gmail.py}.  A made mailbox
 * is copied into an account's table, and the table is compared with what the
 * service holds.  The expected values are worked out from the service's form.
 *
 * A failed check prints the line alone: no id, name or URL goes to the output.
 */

#include "userland/desktop/libonline/accounts.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/mailsync/gmail.h"
#include "userland/desktop/mailsync/gmail-internal.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/remote.h"
#include "userland/desktop/mailsync/waiting.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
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
#define TOKEN		"GM_TOK_SECRET_SENTINEL_47"

/* The labels of the plain example: a user label, one inside it, one hidden. */
#define EXAMPLE_LABELS \
	"{\"id\":\"Label_7\",\"name\":\"Work\"},{\"id\":\"Label_8\",\"name\":\"Work/2027/Q1\"}," \
	"{\"id\":\"Label_9\",\"name\":\"Old\",\"labelListVisibility\":\"labelHide\"}"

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

/* A running sync of one folder, and what the test does between its pages. */
struct sync_context {
	struct mail_env *env;
	struct mb_folder folder;
	struct ol_page last;
	unsigned skipped;
	unsigned fetches;
	unsigned change_before;		/* the fetch before which command is sent; 0: none */
	const char *command;
	size_t least_live;		/* the fewest items seen when a page was fetched */
};

/* What the test does during a sync. */
struct sync_plan {
	unsigned change_before;
	const char *command;
};

/* The times of the example, against the test's clock. */
#define DAY		86400LL
#define HOUR		3600LL
#define OLD_DATE	(1800000000LL - 100LL * DAY)
#define DATA_ROOM	(512U * 1024U)

/* The paths the fake counts. */
#define PATH_PROFILE	"GET /gmail/v1/users/me/profile"
#define PATH_LIST	"GET /gmail/v1/users/me/messages"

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
static void change(const char *command);
static void plan(const char *rules);
static void session_open(struct mail_env *env);
static void session_close(struct mail_env *env);
static void env_open(struct mail_env *env, const char *name);
static void env_close(struct mail_env *env);
static unsigned folders_outcome(struct mail_env *env, char *word, size_t room);
static void folders_call(struct mail_env *env, unsigned expected);
static void fail_unchanged(struct mail_env *env, const char *rules, unsigned expected);
static const struct mb_folder *find_folder(const struct mb_folder *folders, size_t count, const char *id);
static void check_folder(const struct mb_folder *folders, size_t count, const char *id, const char *name, enum mb_role role,
			 const char *parent_id, int64_t unread);
static void snapshot_prefix(struct ol_db *db, const char *prefix, struct snapshot *taken);
static void snapshot_free(struct snapshot *taken);
static size_t snapshot_differences(const struct snapshot *before, const struct snapshot *after, char *first, size_t room);
static void put_mail(struct ol_db *db, const char *folder_id);
static int has_record(struct ol_db *db, const char *prefix, const char *folder_id, const char *suffix);
static int64_t label_requests(void);
static void append(char *data, size_t room, const char *text);
static void test_example(void);
static void test_unread(void);
static void test_nesting(void);
static void test_again(void);
static void test_failures(void);
static void test_refusals(void);
static void page_release(struct ol_page *page);
static void fetch_page(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static unsigned sync_run(struct mail_env *env, const char *folder_id, const struct sync_plan *during, unsigned *skipped, size_t *least_live);
static void sync_ok(struct mail_env *env, const char *folder_id);
static unsigned page_kind(struct mail_env *env, const char *folder_id, const char *mark);
static int item_read(struct ol_db *db, const char *folder_id, const char *id, struct mb_item *item);
static int item_stored(struct ol_db *db, const char *folder_id, const char *id);
static size_t items_live(struct ol_db *db, const char *folder_id);
static int has_message(struct mail_env *env, const char *folder_id, const char *id);
static void check_message(struct mail_env *env, const char *folder_id, const char *id, int64_t date, int read);
static void mark_done(struct mail_env *env, const char *folder_id, const char *expected);
static int64_t requests(const char *key);
static int64_t gets(void);
static void reset_counts(void);
static void env_reopen(struct mail_env *env);
static void data_begin(char *data, size_t room);
static void data_message(char *data, size_t room, const char *id, const char *labels, int64_t date, const char *extra);
static void data_run(char *data, size_t room, const char *prefix, const char *labels, unsigned count, int64_t newest);
static void data_end(char *data, size_t room);
static void put_change(const char *id, const char *labels, int64_t date);
static void labels_change(const char *id, const char *add, const char *remove_names);
static void remove_change(const char *id);
static void test_first_copy(void);
static void test_stopped(void);
static void test_change_while_listing(void);
static void test_delta(void);
static void test_long_history(void);
static void test_expired(void);
static void test_archive(void);
static void test_unreadable(void);
static void test_known_requests(void);
static void test_known(void);
static void *known_work(void *context);
static void test_bodies(void);
static void test_body_troubles(void);
static void test_search(void);
static void test_search_places(void);
static void test_read_flag(void);
static void test_moves(void);
static void test_where(void);
static void test_move_again(void);
static void write_last(char *body, size_t room, size_t *count);
static int message_labels(const char *id, struct gm_message *message);
static unsigned move_call(struct mail_env *env, const char *from_id, const char *id, const char *to_id, char *word, size_t room);
static unsigned read_call(struct mail_env *env, const char *id, int read);
static void where_is(struct mail_env *env, const char *from_id, const char *id, const char *expected_id);
static unsigned body_call(struct mail_env *env, const char *id, int output);
static void check_body(int output, size_t size);
static int scratch_file(struct mail_env *env);
static size_t raw_files(struct mail_env *env);
static unsigned search_call(struct mail_env *env, const char *text, int64_t serial, int *more);
static size_t found_count(struct mail_env *env, int64_t serial);
static int found_read(struct mail_env *env, int64_t serial, const char *folder_id, const char *id, struct mb_item *item);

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
	openlog("mail-gmail-test", LOG_PERROR, LOG_USER);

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
	test_unread();
	test_nesting();
	test_again();
	test_failures();
	test_refusals();
	test_first_copy();
	test_stopped();
	test_change_while_listing();
	test_delta();
	test_long_history();
	test_expired();
	test_archive();
	test_unreadable();
	test_known_requests();
	test_known();
	test_bodies();
	test_body_troubles();
	test_search();
	test_search_places();
	test_read_flag();
	test_moves();
	test_where();
	test_move_again();

	ol_accounts_close(g_accounts);
	printf("mail-gmail: all tests passed\n");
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

/* Changes something at the service. */
static void
change(
	const char *command)
{
	control_call("POST", "/change", command, NULL);
}

/* Sets what the service does to the requests. */
static void
plan(
	const char *rules)
{
	control_call("POST", "/plan", rules, NULL);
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

	(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u", g_service_port);
	(void)snprintf(host, sizeof(host), "127.0.0.1:%u", g_service_port);
	hosts[0] = host;

	memset(&service, 0, sizeof(service));
	service.service = KL_ONLINE_SERVICE_GOOGLE;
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
	env->remote = gm_remote();
	(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/", g_service_port);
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

/* Copies the folders once and tells how it ended. */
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

/* Copies the folders once and checks how it ended. */
static void
folders_call(
	struct mail_env *env,
	unsigned expected)
{
	unsigned kind;

	kind = folders_outcome(env, NULL, 0U);
	if (kind != expected)
		fprintf(stderr, "outcome %u, expected %u\n", kind, expected);
	CHECK(kind == expected);
}

/* A failing copy leaves every record of the table as it was; OL_DONE stands for any failure. */
static void
fail_unchanged(
	struct mail_env *env,
	const char *rules,
	unsigned expected)
{
	struct snapshot before;
	struct snapshot after;
	unsigned kind;
	size_t different;

	/* A new session has no wait left over from the failure before. */
	session_close(env);
	session_open(env);
	plan(rules);
	snapshot_prefix(env->db, "", &before);
	kind = folders_outcome(env, NULL, 0U);
	plan("[]");
	if (expected == OL_DONE)
		CHECK(kind != OL_DONE);
	else
		CHECK(kind == expected);
	snapshot_prefix(env->db, "", &after);
	different = snapshot_differences(&before, &after, NULL, 0U);
	CHECK(different == 0U);
	snapshot_free(&before);
	snapshot_free(&after);
}

/* The requests for one label's numbers. */
static int64_t
label_requests(void)
{
	struct mj_value *stats;
	struct mj_value *counts;
	struct mj_value *entry;
	int64_t number;
	int64_t sum;
	int differs;
	int error;

	stats = control_get("/stats");
	counts = ol_json_object(stats, "counts");
	CHECK(counts != NULL);
	sum = 0;
	for (entry = counts->child; entry != NULL; entry = entry->next) {
		differs = strncmp(entry->key, "GET /gmail/v1/users/me/labels/", 30U);
		if (differs != 0)
			continue;
		number = 0;
		error = ol_json_integer(counts, entry->key, &number);
		CHECK(error == 0);
		sum += number;
	}
	mj_free(stats);
	return sum;
}

/* Adds text to the data being made. */
static void
append(
	char *data,
	size_t room,
	const char *text)
{
	size_t used;

	used = strlen(data);
	CHECK(used + strlen(text) + 1U <= room);
	(void)strcpy(data + used, text);
}

/* The labels of the service's example as folders: five of them. */
static void
test_example(void)
{
	struct mail_env env;
	struct mb_folder *folders;
	unsigned can;
	unsigned wanted;
	size_t count;
	int error;

	serve("{\"system\":[\"INBOX\",\"SENT\",\"CATEGORY_SOCIAL\"],\"labels\":[" EXAMPLE_LABELS "]}");
	env_open(&env, "example");
	folders_call(&env, OL_DONE);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 5U);
	check_folder(folders, count, "INBOX", "Inbox", MB_ROLE_INBOX, NULL, 0);
	check_folder(folders, count, "SENT", "Sent", MB_ROLE_SENT, NULL, -1);
	check_folder(folders, count, "archive", "Archive", MB_ROLE_ARCHIVE, NULL, -1);
	check_folder(folders, count, "Label_7", "Work", MB_ROLE_NONE, NULL, 0);
	check_folder(folders, count, "Label_8", "2027/Q1", MB_ROLE_NONE, "Label_7", 0);
	mb_folders_free(folders, count);
	can = 0U;
	error = mb_can_read(env.db, &can);
	CHECK(error == 0);
	wanted = MB_CAN_SEARCH;
	if (env.remote->read != NULL && env.remote->move != NULL)
		wanted |= MB_CAN_MOVE;
	CHECK(can == wanted);
	env_close(&env);
}

/* The unread numbers, and only thirty of the user's labels are asked. */
static void
test_unread(void)
{
	static char data[16384];
	struct mail_env env;
	struct mb_folder *folders;
	char element[160];
	size_t count;
	unsigned at;
	int64_t asked;
	int error;

	serve("{\"labels\":[{\"id\":\"Label_7\",\"name\":\"Work\"}],\"messages\":["
	      "{\"id\":\"m1\",\"labels\":[\"UNREAD\",\"INBOX\"]},{\"id\":\"m2\",\"labels\":[\"UNREAD\",\"INBOX\"]},"
	      "{\"id\":\"m3\",\"labels\":[\"UNREAD\",\"INBOX\"]},{\"id\":\"m4\",\"labels\":[\"INBOX\"]},"
	      "{\"id\":\"m5\",\"labels\":[\"UNREAD\",\"Label_7\"]},{\"id\":\"m6\",\"labels\":[\"UNREAD\",\"Label_7\"]}]}");
	env_open(&env, "unread");
	folders_call(&env, OL_DONE);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 7U);
	check_folder(folders, count, "INBOX", "Inbox", MB_ROLE_INBOX, NULL, 3);
	check_folder(folders, count, "Label_7", "Work", MB_ROLE_NONE, NULL, 2);
	check_folder(folders, count, "SPAM", "Junk", MB_ROLE_JUNK, NULL, 0);
	check_folder(folders, count, "SENT", "Sent", MB_ROLE_SENT, NULL, -1);
	check_folder(folders, count, "DRAFT", "Drafts", MB_ROLE_DRAFTS, NULL, -1);
	check_folder(folders, count, "TRASH", "Trash", MB_ROLE_TRASH, NULL, -1);
	check_folder(folders, count, "archive", "Archive", MB_ROLE_ARCHIVE, NULL, -1);
	mb_folders_free(folders, count);
	env_close(&env);

	/* Forty labels, given out of order: the first thirty by name are asked. */
	(void)strcpy(data, "{\"labels\":[");
	for (at = 0U; at < 40U; at++) {
		(void)snprintf(element, sizeof(element), "%s{\"id\":\"L%02u\",\"name\":\"N%02u\"}",
			       at == 0U ? "" : ",", (at * 7U) % 40U, (at * 7U) % 40U);
		append(data, sizeof(data), element);
	}
	append(data, sizeof(data), "]}");
	serve(data);
	env_open(&env, "forty");
	folders_call(&env, OL_DONE);
	asked = label_requests();
	CHECK(asked == 32);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 46U);
	check_folder(folders, count, "L00", "N00", MB_ROLE_NONE, NULL, 0);
	check_folder(folders, count, "L29", "N29", MB_ROLE_NONE, NULL, 0);
	check_folder(folders, count, "L30", "N30", MB_ROLE_NONE, NULL, -1);
	check_folder(folders, count, "L39", "N39", MB_ROLE_NONE, NULL, -1);
	mb_folders_free(folders, count);

	/* One gone while it was asked for has no number; the others have. */
	session_close(&env);
	session_open(&env);
	plan("[{\"when\":{\"method\":\"GET\",\"path\":\"/labels/L05$\",\"count\":null},"
	     "\"do\":{\"status\":404,\"reason\":\"notFound\",\"error_shape\":\"google\"}}]");
	folders_call(&env, OL_DONE);
	plan("[]");
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	check_folder(folders, count, "L04", "N04", MB_ROLE_NONE, NULL, 0);
	check_folder(folders, count, "L05", "N05", MB_ROLE_NONE, NULL, -1);
	mb_folders_free(folders, count);
	env_close(&env);
}

/* Labels inside labels. */
static void
test_nesting(void)
{
	struct mail_env env;
	struct mb_folder *folders;
	size_t count;
	int error;

	serve("{\"labels\":[{\"id\":\"Labc\",\"name\":\"A/B/C\"},{\"id\":\"Lab2\",\"name\":\"AB\"},{\"id\":\"La\",\"name\":\"A\"},"
	      "{\"id\":\"Lab\",\"name\":\"A/B\"},{\"id\":\"Lxy\",\"name\":\"X/Y\"},"
	      "{\"id\":\"Lh\",\"name\":\"H\",\"labelListVisibility\":\"labelHide\"},{\"id\":\"Lhk\",\"name\":\"H/K\"}]}");
	env_open(&env, "nesting");
	folders_call(&env, OL_DONE);
	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	check_folder(folders, count, "La", "A", MB_ROLE_NONE, NULL, 0);
	check_folder(folders, count, "Lab", "B", MB_ROLE_NONE, "La", 0);
	check_folder(folders, count, "Labc", "C", MB_ROLE_NONE, "Lab", 0);
	check_folder(folders, count, "Lab2", "AB", MB_ROLE_NONE, NULL, 0);
	check_folder(folders, count, "Lxy", "X/Y", MB_ROLE_NONE, NULL, 0);
	check_folder(folders, count, "Lhk", "H/K", MB_ROLE_NONE, NULL, 0);
	CHECK(find_folder(folders, count, "Lh") == NULL);
	mb_folders_free(folders, count);
	env_close(&env);
}

/* A second copy changes only what changed, and a label gone takes its mail. */
static void
test_again(void)
{
	struct mail_env env;
	struct snapshot before;
	struct snapshot after;
	char stream[MB_STREAM_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char first[OL_DB_KEY_MAX + 1U];
	uint64_t serial;
	size_t different;
	int there;
	int compare;
	int error;

	serve("{\"labels\":[" EXAMPLE_LABELS "]}");
	env_open(&env, "again");
	folders_call(&env, OL_DONE);
	serial = ol_db_serial(env.db);
	folders_call(&env, OL_DONE);
	CHECK(ol_db_serial(env.db) == serial);

	/* A new name, then a new number: one record each. */
	error = mb_stream("Label_7", stream);
	CHECK(error == 0);
	(void)snprintf(key, sizeof(key), "k/folder/%s", stream);
	snapshot_prefix(env.db, "", &before);
	change("{\"op\":\"label_put\",\"id\":\"Label_7\",\"name\":\"Job\"}");
	change("{\"op\":\"label_put\",\"id\":\"Label_8\",\"name\":\"Job/2027/Q1\"}");
	folders_call(&env, OL_DONE);
	snapshot_prefix(env.db, "", &after);
	different = snapshot_differences(&before, &after, first, sizeof(first));
	CHECK(different == 1U);
	compare = strcmp(first, key);
	CHECK(compare == 0);
	snapshot_free(&before);
	snapshot_free(&after);
	snapshot_prefix(env.db, "", &before);
	change("{\"op\":\"msg_put\",\"id\":\"m9\",\"labels\":[\"UNREAD\",\"Label_7\"]}");
	folders_call(&env, OL_DONE);
	snapshot_prefix(env.db, "", &after);
	different = snapshot_differences(&before, &after, first, sizeof(first));
	CHECK(different == 1U);
	compare = strcmp(first, key);
	CHECK(compare == 0);
	snapshot_free(&before);
	snapshot_free(&after);

	/* The label goes: its mail, mark and record go; the inner one is alone. */
	put_mail(env.db, "Label_7");
	put_mail(env.db, "Label_8");
	change("{\"op\":\"label_remove\",\"id\":\"Label_7\"}");
	folders_call(&env, OL_DONE);
	there = has_record(env.db, "k/folder/", "Label_7", "");
	CHECK(!there);
	there = has_record(env.db, "i/", "Label_7", "/x");
	CHECK(!there);
	there = has_record(env.db, "m/", "Label_7", "");
	CHECK(!there);
	there = has_record(env.db, "i/", "Label_8", "/x");
	CHECK(there);
	env_close(&env);
}

/* A request that fails in the middle changes nothing. */
static void
test_failures(void)
{
	struct mail_env env;

	serve("{\"labels\":[{\"id\":\"La\",\"name\":\"A\"},{\"id\":\"Lb\",\"name\":\"B\"},{\"id\":\"Lc\",\"name\":\"C\"},"
	      "{\"id\":\"Ld\",\"name\":\"D\"},{\"id\":\"Le\",\"name\":\"E\"},{\"id\":\"Lf\",\"name\":\"F\"}]}");
	env_open(&env, "failures");
	folders_call(&env, OL_DONE);
	change("{\"op\":\"label_put\",\"id\":\"Lf\",\"name\":\"G\"}");
	change("{\"op\":\"label_remove\",\"id\":\"La\"}");

	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"/labels$\",\"count\":null},"
		       "\"do\":{\"status\":500,\"reason\":\"backendError\",\"error_shape\":\"google\",\"retry_after\":120}}]", OL_SERVER);
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"/labels/\",\"from\":5,\"count\":null},"
		       "\"do\":{\"status\":429,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\",\"retry_after\":120}}]", OL_WAIT);
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"/labels$\",\"count\":null},"
		       "\"do\":{\"cut_body\":true}}]", OL_DONE);
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"/labels$\",\"count\":null},"
		       "\"do\":{\"bad_json\":true}}]", OL_BROKEN);

	env_close(&env);
}

/* Lists without an inbox and the service's refusals. */
static void
test_refusals(void)
{
	struct mail_env env;
	char word[65];
	unsigned kind;
	int compare;

	serve("{\"labels\":[" EXAMPLE_LABELS "]}");
	env_open(&env, "refusals");
	folders_call(&env, OL_DONE);
	change("{\"op\":\"load\",\"data\":{\"no_inbox\":true,\"labels\":[]}}");
	fail_unchanged(&env, "[]", OL_BROKEN);
	change("{\"op\":\"load\",\"data\":{\"empty_list\":true}}");
	fail_unchanged(&env, "[]", OL_BROKEN);
	change("{\"op\":\"load\",\"data\":{}}");

	session_close(&env);
	session_open(&env);
	plan("[{\"when\":{\"method\":\"GET\",\"path\":\"/labels$\",\"count\":null},"
	     "\"do\":{\"status\":400,\"reason\":\"failedPrecondition\",\"error_shape\":\"google\"}}]");
	kind = folders_outcome(&env, word, sizeof(word));
	CHECK(kind == OL_DENIED);
	compare = strcmp(word, "no_mailbox");
	CHECK(compare == 0);
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"/labels$\",\"count\":null},"
		       "\"do\":{\"status\":403,\"reason\":\"dailyLimitExceeded\",\"error_shape\":\"google\",\"retry_after\":120}}]", OL_WAIT);
	fail_unchanged(&env, "[{\"when\":{\"method\":\"GET\",\"path\":\"/labels$\",\"count\":null},"
		       "\"do\":{\"status\":403,\"reason\":\"insufficientPermissions\",\"error_shape\":\"google\"}}]", OL_DENIED);
	env_close(&env);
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

/* Releases what a page holds. */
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
	free(page->extra);
	memset(page, 0, sizeof(*page));
}

/* The page function ol_sync_run calls: the adapter's, with the test's changes between. */
static void
fetch_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct sync_context *sync;
	size_t live;

	sync = context;
	page_release(&sync->last);
	sync->fetches++;
	if (sync->fetches == sync->change_before)
		change(sync->command);
	live = items_live(sync->env->db, sync->folder.id);
	if (live < sync->least_live)
		sync->least_live = live;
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

/* Syncs one folder once and gives how it ended; a user label's folder has no role. */
static unsigned
sync_run(
	struct mail_env *env,
	const char *folder_id,
	const struct sync_plan *during,
	unsigned *skipped,
	size_t *least_live)
{
	struct sync_context sync;
	struct ol_outcome outcome;
	char *id;
	unsigned kind;
	int differs;
	int again;
	int error;

	memset(&sync, 0, sizeof(sync));
	memset(&outcome, 0, sizeof(outcome));
	sync.env = env;
	sync.least_live = (size_t)-1;
	if (during != NULL) {
		sync.change_before = during->change_before;
		sync.command = during->command;
	}
	id = strdup(folder_id);
	CHECK(id != NULL);
	sync.folder.id = id;
	differs = strncmp(folder_id, "Label_", 6U);
	if (differs != 0)
		sync.folder.role = MB_ROLE_INBOX;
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
	if (least_live != NULL)
		*least_live = sync.least_live;
	return kind;
}

/* Syncs one folder, which must end well. */
static void
sync_ok(
	struct mail_env *env,
	const char *folder_id)
{
	unsigned kind;

	kind = sync_run(env, folder_id, NULL, NULL, NULL);
	if (kind != OL_DONE)
		fprintf(stderr, "outcome %u, expected done\n", kind);
	CHECK(kind == OL_DONE);
}

/* The outcome of one page asked directly with a mark. */
static unsigned
page_kind(
	struct mail_env *env,
	const char *folder_id,
	const char *mark)
{
	struct mb_folder folder;
	struct ol_page page;
	struct ol_outcome outcome;
	char *id;
	unsigned kind;
	int error;

	memset(&folder, 0, sizeof(folder));
	memset(&page, 0, sizeof(page));
	memset(&outcome, 0, sizeof(outcome));
	id = strdup(folder_id);
	CHECK(id != NULL);
	folder.id = id;
	folder.role = MB_ROLE_INBOX;
	error = mb_stream(folder_id, folder.stream);
	CHECK(error == 0);
	env->remote->page(&env->line, &folder, mark, 0, &page, &outcome);
	kind = outcome.kind;
	ol_outcome_clear(&outcome);
	page_release(&page);
	free(id);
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

/* Whether the table has any record of a message, gone or not. */
static int
item_stored(
	struct ol_db *db,
	const char *folder_id,
	const char *id)
{
	char stream[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	void *value;
	size_t length;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	error = mb_key(stream, id, key);
	CHECK(error == 0);
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error == ENOENT)
		return 0;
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

/* Whether a folder shows a message. */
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
	if (found)
		mb_item_clear(&item);
	return found;
}

/* Checks the head, date and marks of a message data_message made. */
static void
check_message(
	struct mail_env *env,
	const char *folder_id,
	const char *id,
	int64_t date,
	int read)
{
	struct mb_item item;
	char expected[128];
	int found;
	int differs;

	mb_item_init(&item);
	found = item_read(env->db, folder_id, id, &item);
	CHECK(found == 1);
	CHECK(item.date == date);
	CHECK(item.read == read);
	CHECK(item.size == 100);
	CHECK(item.from.name != NULL && item.from.address != NULL);
	differs = strcmp(item.from.name, "Ann Example");
	CHECK(differs == 0);
	differs = strcmp(item.from.address, "ann@example.com");
	CHECK(differs == 0);
	CHECK(item.to_count == 1U);
	differs = strcmp(item.to[0].address, "me@example.com");
	CHECK(differs == 0);
	(void)snprintf(expected, sizeof(expected), "s %s", id);
	CHECK(item.subject != NULL);
	differs = strcmp(item.subject, expected);
	CHECK(differs == 0);
	(void)snprintf(expected, sizeof(expected), "p %s & q", id);
	CHECK(item.preview != NULL);
	differs = strcmp(item.preview, expected);
	CHECK(differs == 0);
	CHECK(item.thread != NULL);
	differs = strcmp(item.thread, id);
	CHECK(differs == 0);
	mb_item_clear(&item);
}

/* Checks the mark the next run of a folder starts from. */
static void
mark_done(
	struct mail_env *env,
	const char *folder_id,
	const char *expected)
{
	char stream[MB_STREAM_ROOM];
	char key[64];
	struct mj_value *root;
	const char *done;
	void *value;
	size_t length;
	int differs;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	(void)snprintf(key, sizeof(key), "m/%s", stream);
	value = NULL;
	length = 0U;
	error = ol_db_get(env->db, key, &value, &length);
	CHECK(error == 0);
	root = NULL;
	error = ol_json_parse(value, length, &root);
	CHECK(error == 0);
	done = ol_json_text(root, "done");
	CHECK(done != NULL);
	differs = strcmp(done, expected);
	if (differs != 0)
		fprintf(stderr, "mark %s, expected %s\n", done, expected);
	CHECK(differs == 0);
	mj_free(root);
	free(value);
}

/* The requests of one method and path since the counts were reset. */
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

/* The requests of one message since the data was loaded. */
static int64_t
gets(void)
{
	struct mj_value *data;
	int64_t number;
	int error;

	data = control_get("/data");
	error = ol_json_integer(data, "gets", &number);
	CHECK(error == 0);
	mj_free(data);
	return number;
}

/* Forgets the counts and the plan of the fake. */
static void
reset_counts(void)
{
	control_call("POST", "/reset", "{}", NULL);
	control_call("POST", "/plan", "[]", NULL);
}

/* Ends the session, which may hold a wait, and begins another with the same adapter. */
static void
env_reopen(
	struct mail_env *env)
{
	session_close(env);
	session_open(env);
}

/* Starts the data of a mailbox with the two user labels. */
static void
data_begin(
	char *data,
	size_t room)
{
	(void)snprintf(data, room, "{\"labels\":[{\"id\":\"Label_7\",\"name\":\"Work\"},{\"id\":\"Label_8\",\"name\":\"Old\"}],"
		       "\"messages\":[");
}

/* One message of the data; extra is more members, each with its comma first. */
static void
data_message(
	char *data,
	size_t room,
	const char *id,
	const char *labels,
	int64_t date,
	const char *extra)
{
	char one[1024];
	size_t length;
	int written;

	written = snprintf(one, sizeof(one),
			   "{\"id\":\"%s\",\"labels\":[%s],\"date\":%lld,\"snippet\":\"p %s &amp; q\","
			   "\"headers\":[{\"name\":\"From\",\"value\":\"Ann Example <ann@example.com>\"},"
			   "{\"name\":\"To\",\"value\":\"me@example.com\"},{\"name\":\"Subject\",\"value\":\"s %s\"}]%s}",
			   id, labels, (long long)date, id, id, extra);
	CHECK(written > 0 && (size_t)written < sizeof(one));
	length = strlen(data);
	CHECK(length > 0U);
	if (data[length - 1U] != '[')
		append(data, room, ",");
	append(data, room, one);
}

/* count messages prefix0 and so on, prefix0 the newest, an hour apart. */
static void
data_run(
	char *data,
	size_t room,
	const char *prefix,
	const char *labels,
	unsigned count,
	int64_t newest)
{
	char id[64];
	unsigned at;

	for (at = 0U; at < count; at++) {
		(void)snprintf(id, sizeof(id), "%s%u", prefix, at);
		data_message(data, room, id, labels, newest - (int64_t)at * HOUR, "");
	}
}

/* Ends the data. */
static void
data_end(
	char *data,
	size_t room)
{
	append(data, room, "]}");
}

/* A message arrives, or one is put again. */
static void
put_change(
	const char *id,
	const char *labels,
	int64_t date)
{
	char command[1024];
	int written;

	written = snprintf(command, sizeof(command),
			   "{\"op\":\"msg_put\",\"id\":\"%s\",\"labels\":[%s],\"date\":%lld,\"snippet\":\"p %s &amp; q\","
			   "\"headers\":[{\"name\":\"From\",\"value\":\"Ann Example <ann@example.com>\"},"
			   "{\"name\":\"To\",\"value\":\"me@example.com\"},{\"name\":\"Subject\",\"value\":\"s %s\"}]}",
			   id, labels, (long long)date, id, id);
	CHECK(written > 0 && (size_t)written < sizeof(command));
	change(command);
}

/* A message's labels change. */
static void
labels_change(
	const char *id,
	const char *add,
	const char *remove_names)
{
	char command[512];
	int written;

	written = snprintf(command, sizeof(command), "{\"op\":\"msg_labels\",\"id\":\"%s\",\"add\":[%s],\"remove\":[%s]}",
			   id, add, remove_names);
	CHECK(written > 0 && (size_t)written < sizeof(command));
	change(command);
}

/* A message is deleted for good. */
static void
remove_change(
	const char *id)
{
	char command[256];

	(void)snprintf(command, sizeof(command), "{\"op\":\"msg_remove\",\"id\":\"%s\"}", id);
	change(command);
}

/* The first reading: the newest of any age, then all of the last ninety days. */
static void
test_first_copy(void)
{
	struct mail_env env;
	char *data;
	size_t live;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_run(data, DATA_ROOM, "in", "\"INBOX\"", 60U, g_now);
	data_run(data, DATA_ROOM, "old", "\"INBOX\"", 40U, OLD_DATE);
	data_run(data, DATA_ROOM, "far", "\"Label_7\"", 40U, OLD_DATE);
	data_run(data, DATA_ROOM, "new", "\"Label_8\",\"UNREAD\"", 10U, g_now);
	data_run(data, DATA_ROOM, "past", "\"Label_8\"", 40U, OLD_DATE);
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "first");

	sync_ok(&env, "INBOX");
	live = items_live(env.db, "INBOX");
	CHECK(live == 60U);
	CHECK(has_message(&env, "INBOX", "in59"));
	CHECK(!has_message(&env, "INBOX", "old0"));
	check_message(&env, "INBOX", "in0", g_now, 1);
	check_message(&env, "INBOX", "in59", g_now - 59LL * HOUR, 1);

	sync_ok(&env, "Label_7");
	live = items_live(env.db, "Label_7");
	CHECK(live == 25U);
	CHECK(has_message(&env, "Label_7", "far24"));
	CHECK(!has_message(&env, "Label_7", "far25"));

	sync_ok(&env, "Label_8");
	live = items_live(env.db, "Label_8");
	CHECK(live == 25U);
	CHECK(has_message(&env, "Label_8", "new9"));
	CHECK(has_message(&env, "Label_8", "past14"));
	CHECK(!has_message(&env, "Label_8", "past15"));
	check_message(&env, "Label_8", "new3", g_now - 3LL * HOUR, 0);

	env_close(&env);
}

/* A reading stopped by a failure goes on where it stopped. */
static void
test_stopped(void)
{
	struct mail_env env;
	char *data;
	unsigned kind;
	size_t live;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_run(data, DATA_ROOM, "in", "\"INBOX\"", 80U, g_now);
	data_run(data, DATA_ROOM, "w", "\"Label_7\"", 40U, g_now);
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "stopped");

	/* The third page of the ninety days fails: two are kept. */
	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"/messages$\",\"from\":4,\"count\":null},"
		     "\"do\":{\"status\":500,\"reason\":\"backendError\",\"error_shape\":\"google\",\"retry_after\":120}}]", NULL);
	kind = sync_run(&env, "INBOX", NULL, NULL, NULL);
	CHECK(kind == OL_SERVER);
	live = items_live(env.db, "INBOX");
	CHECK(live == 50U);

	/* The next run goes on: no profile, the two pages left. */
	reset_counts();
	env_reopen(&env);
	sync_ok(&env, "INBOX");
	live = items_live(env.db, "INBOX");
	CHECK(live == 80U);
	CHECK(requests(PATH_PROFILE) == 0);
	CHECK(requests(PATH_LIST) == 2);

	/* One message's 429 drops its page. */
	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"/messages/\",\"from\":30,\"count\":null},"
		     "\"do\":{\"status\":429,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\",\"retry_after\":120}}]", NULL);
	kind = sync_run(&env, "Label_7", NULL, NULL, NULL);
	CHECK(kind == OL_WAIT);
	live = items_live(env.db, "Label_7");
	CHECK(live == 25U);
	reset_counts();
	env_reopen(&env);
	sync_ok(&env, "Label_7");
	live = items_live(env.db, "Label_7");
	CHECK(live == 40U);

	env_close(&env);
}

/* Mail arriving and deleted while the pages are listed is right after the next changes. */
static void
test_change_while_listing(void)
{
	struct mail_env env;
	struct sync_plan during;
	char *data;
	char command[1024];
	unsigned kind;
	size_t live;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_run(data, DATA_ROOM, "in", "\"INBOX\"", 60U, g_now);
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "listing");

	/* One arrives before the second page. */
	(void)snprintf(command, sizeof(command),
		       "{\"op\":\"msg_put\",\"id\":\"n1\",\"labels\":[\"INBOX\"],\"date\":%lld}", (long long)(g_now + 60));
	during.change_before = 2U;
	during.command = command;
	kind = sync_run(&env, "INBOX", &during, NULL, NULL);
	CHECK(kind == OL_DONE);
	CHECK(has_message(&env, "INBOX", "n1"));

	/* One listed already and one not yet listed are deleted. */
	remove_change("in5");
	sync_ok(&env, "INBOX");
	CHECK(!has_message(&env, "INBOX", "in5"));
	env_close(&env);

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_run(data, DATA_ROOM, "in", "\"INBOX\"", 60U, g_now);
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "listing-2");
	during.change_before = 2U;
	during.command = "{\"op\":\"msg_remove\",\"id\":\"in40\"}";
	kind = sync_run(&env, "INBOX", &during, NULL, NULL);
	CHECK(kind == OL_DONE);
	remove_change("in5");
	sync_ok(&env, "INBOX");
	live = items_live(env.db, "INBOX");
	CHECK(live == 58U);
	CHECK(!has_message(&env, "INBOX", "in5"));
	CHECK(!has_message(&env, "INBOX", "in40"));
	CHECK(!item_stored(env.db, "INBOX", "in40"));
	CHECK(has_message(&env, "INBOX", "in59"));
	env_close(&env);
}

/* Every kind of change, seen from four folders. */
static void
test_delta(void)
{
	struct mail_env env;
	static const char *const folders[] = { "INBOX", "Label_7", "archive", "TRASH" };
	char *data;
	size_t at;
	size_t live;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_message(data, DATA_ROOM, "a", "\"INBOX\",\"UNREAD\"", g_now - HOUR, "");
	data_message(data, DATA_ROOM, "b", "\"INBOX\"", g_now - 2 * HOUR, "");
	data_message(data, DATA_ROOM, "c", "\"INBOX\"", g_now - 3 * HOUR, "");
	data_message(data, DATA_ROOM, "d", "\"INBOX\"", g_now - 4 * HOUR, "");
	data_message(data, DATA_ROOM, "e", "\"Label_7\"", g_now - 5 * HOUR, "");
	data_message(data, DATA_ROOM, "f", "\"STARRED\"", g_now - 6 * HOUR, "");
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "delta");
	for (at = 0U; at < 4U; at++)
		sync_ok(&env, folders[at]);
	live = items_live(env.db, "INBOX");
	CHECK(live == 4U);
	check_message(&env, "INBOX", "a", g_now - HOUR, 0);

	labels_change("a", "", "\"UNREAD\"");
	put_change("n", "\"INBOX\",\"UNREAD\"", g_now);
	labels_change("b", "\"Label_7\"", "");
	labels_change("c", "", "\"INBOX\"");
	labels_change("d", "\"TRASH\"", "\"INBOX\"");
	remove_change("e");
	for (at = 0U; at < 4U; at++)
		sync_ok(&env, folders[at]);

	live = items_live(env.db, "INBOX");
	CHECK(live == 3U);
	check_message(&env, "INBOX", "a", g_now - HOUR, 1);
	check_message(&env, "INBOX", "n", g_now, 0);
	CHECK(has_message(&env, "INBOX", "b"));
	live = items_live(env.db, "Label_7");
	CHECK(live == 1U);
	CHECK(has_message(&env, "Label_7", "b"));
	live = items_live(env.db, "archive");
	CHECK(live == 2U);
	CHECK(has_message(&env, "archive", "c"));
	CHECK(has_message(&env, "archive", "f"));
	live = items_live(env.db, "TRASH");
	CHECK(live == 1U);
	CHECK(has_message(&env, "TRASH", "d"));

	/* A message never in a folder leaves nothing in it. */
	CHECK(!item_stored(env.db, "TRASH", "a"));
	env_close(&env);
}

/* Changes over several pages: the next run starts at the first page's number. */
static void
test_long_history(void)
{
	struct mail_env env;
	struct sync_plan during;
	struct snapshot before;
	struct snapshot after;
	char *data;
	char command[512];
	char first[256];
	char id[32];
	uint64_t serial;
	unsigned kind;
	unsigned at;
	size_t live;
	size_t differences;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_run(data, DATA_ROOM, "in", "\"INBOX\"", 5U, g_now - DAY);
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "history");
	sync_ok(&env, "INBOX");
	mark_done(&env, "INBOX", "1;H;1000");

	for (at = 0U; at < 130U; at++) {
		(void)snprintf(id, sizeof(id), "h%u", at);
		put_change(id, "\"INBOX\"", g_now - (int64_t)at);
	}
	(void)snprintf(command, sizeof(command),
		       "{\"op\":\"msg_put\",\"id\":\"z\",\"labels\":[\"INBOX\"],\"date\":%lld}", (long long)g_now);
	during.change_before = 2U;
	during.command = command;
	kind = sync_run(&env, "INBOX", &during, NULL, NULL);
	CHECK(kind == OL_DONE);
	live = items_live(env.db, "INBOX");
	CHECK(live == 136U);
	mark_done(&env, "INBOX", "1;H;1130");

	sync_ok(&env, "INBOX");
	CHECK(has_message(&env, "INBOX", "z"));
	mark_done(&env, "INBOX", "1;H;1131");

	/* Nothing changed: no item, and only the mark may be written. */
	serial = ol_db_serial(env.db);
	snapshot_prefix(env.db, "i/", &before);
	sync_ok(&env, "INBOX");
	snapshot_prefix(env.db, "i/", &after);
	differences = snapshot_differences(&before, &after, first, sizeof(first));
	CHECK(differences == 0U);
	CHECK(ol_db_serial(env.db) <= serial + 1U);
	snapshot_free(&before);
	snapshot_free(&after);
	env_close(&env);
}

/* A history too old, or a mark that cannot be read, makes all be read again. */
static void
test_expired(void)
{
	struct mail_env env;
	char *data;
	size_t least;
	size_t live;
	unsigned kind;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_run(data, DATA_ROOM, "in", "\"INBOX\"", 40U, g_now);
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "expired");
	sync_ok(&env, "INBOX");

	remove_change("in3");
	put_change("n", "\"INBOX\"", g_now + 60);
	change("{\"op\":\"expire_marks\"}");
	kind = sync_run(&env, "INBOX", NULL, NULL, &least);
	if (kind == OL_MARK_GONE)
		kind = sync_run(&env, "INBOX", NULL, NULL, &least);
	CHECK(kind == OL_DONE);
	CHECK(least >= 39U);
	live = items_live(env.db, "INBOX");
	CHECK(live == 40U);
	CHECK(!has_message(&env, "INBOX", "in3"));
	CHECK(has_message(&env, "INBOX", "n"));

	kind = page_kind(&env, "INBOX", "x");
	CHECK(kind == OL_MARK_GONE);
	kind = page_kind(&env, "INBOX", "2;H;1");
	CHECK(kind == OL_MARK_GONE);
	kind = page_kind(&env, "INBOX", "1;H;abc");
	CHECK(kind == OL_MARK_GONE);
	kind = page_kind(&env, "INBOX", "1;D;1;2;");
	CHECK(kind == OL_MARK_GONE);
	kind = page_kind(&env, "INBOX", "1;B;1;2;tok");
	CHECK(kind == OL_MARK_GONE);
	env_close(&env);
}

/* The archive holds what no place of the service holds; a removed label's folder is missing. */
static void
test_archive(void)
{
	struct mail_env env;
	char *data;
	size_t live;
	unsigned kind;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_message(data, DATA_ROOM, "flag", "\"STARRED\"", g_now, "");
	data_message(data, DATA_ROOM, "work", "\"Label_7\"", g_now - HOUR, "");
	data_message(data, DATA_ROOM, "sent", "\"SENT\"", g_now - 2 * HOUR, "");
	data_message(data, DATA_ROOM, "spam", "\"SPAM\"", g_now - 3 * HOUR, "");
	data_message(data, DATA_ROOM, "chat", "\"CHAT\"", g_now - 4 * HOUR, "");
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "archive");

	sync_ok(&env, "archive");
	live = items_live(env.db, "archive");
	CHECK(live == 2U);
	CHECK(has_message(&env, "archive", "flag"));
	CHECK(has_message(&env, "archive", "work"));
	sync_ok(&env, "SPAM");
	live = items_live(env.db, "SPAM");
	CHECK(live == 1U);

	change("{\"op\":\"label_remove\",\"id\":\"Label_7\"}");
	kind = sync_run(&env, "Label_7", NULL, NULL, NULL);
	CHECK(kind == OL_MISSING);
	env_close(&env);
}

/* A message that cannot be read is passed over; a failed request is not. */
static void
test_unreadable(void)
{
	struct mail_env env;
	char *data;
	unsigned skipped;
	unsigned kind;
	size_t live;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_message(data, DATA_ROOM, "good", "\"INBOX\"", g_now, "");
	data_message(data, DATA_ROOM, "noid", "\"INBOX\"", g_now - HOUR, ",\"no_id\":true");
	data_message(data, DATA_ROOM, "bad id", "\"INBOX\"", g_now - 2 * HOUR, "");
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);

	/* 2026-10-05 09:41 +0900 is 1791160860; without a header the time is now. */
	put_change("dated", "\"INBOX\"", g_now - 3 * HOUR);
	change("{\"op\":\"msg_put\",\"id\":\"dated\",\"labels\":[\"INBOX\"],\"date\":1,\"bad_date\":true,"
	       "\"headers\":[{\"name\":\"Date\",\"value\":\"Mon, 5 Oct 2026 09:41:00 +0900\"}]}");
	change("{\"op\":\"msg_put\",\"id\":\"nodate\",\"labels\":[\"INBOX\"],\"date\":2,\"bad_date\":true}");
	env_open(&env, "unreadable");

	kind = sync_run(&env, "INBOX", NULL, &skipped, NULL);
	CHECK(kind == OL_DONE);
	CHECK(skipped == 2U);
	live = items_live(env.db, "INBOX");
	CHECK(live == 3U);
	CHECK(has_message(&env, "INBOX", "good"));
	{
		struct mb_item item;
		int found;

		mb_item_init(&item);
		found = item_read(env.db, "INBOX", "dated", &item);
		CHECK(found == 1);
		CHECK(item.date == 1791160860LL);
		mb_item_clear(&item);
		mb_item_init(&item);
		found = item_read(env.db, "INBOX", "nodate", &item);
		CHECK(found == 1);
		CHECK(item.date == g_now);
		mb_item_clear(&item);
	}
	env_close(&env);

	/* A reply that is no JSON, or a 500, drops the page. */
	env_open(&env, "unreadable-2");
	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"/messages/\",\"count\":null},"
		     "\"do\":{\"bad_json\":true}}]", NULL);
	kind = sync_run(&env, "INBOX", NULL, NULL, NULL);
	CHECK(kind == OL_BROKEN);
	live = items_live(env.db, "INBOX");
	CHECK(live == 0U);
	reset_counts();
	env_reopen(&env);
	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"/messages/\",\"count\":null},"
		     "\"do\":{\"status\":500,\"reason\":\"backendError\",\"error_shape\":\"google\",\"retry_after\":120}}]", NULL);
	kind = sync_run(&env, "INBOX", NULL, NULL, NULL);
	CHECK(kind == OL_SERVER);
	live = items_live(env.db, "INBOX");
	CHECK(live == 0U);
	reset_counts();
	env_close(&env);
}

/* A message taken for one folder is not taken again for another. */
static void
test_known_requests(void)
{
	struct mail_env env;
	char *data;
	int64_t before;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_run(data, DATA_ROOM, "in", "\"INBOX\"", 59U, g_now);
	data_message(data, DATA_ROOM, "both", "\"INBOX\",\"Label_7\",\"UNREAD\"", g_now - 100 * HOUR, "");
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "known");

	sync_ok(&env, "INBOX");
	CHECK(gets() == 60);
	sync_ok(&env, "Label_7");
	CHECK(gets() == 60);

	labels_change("both", "", "\"UNREAD\"");
	before = gets();
	sync_ok(&env, "INBOX");
	sync_ok(&env, "Label_7");
	CHECK(gets() == before + 1);
	check_message(&env, "INBOX", "both", g_now - 100 * HOUR, 1);
	check_message(&env, "Label_7", "both", g_now - 100 * HOUR, 1);
	env_close(&env);
}

/* What is kept: a number's limit, the newest thousand, and two threads at once. */
static void
test_known(void)
{
	struct gm_known *known;
	struct gm_message message;
	struct gm_message taken;
	pthread_t threads[2];
	char id[32];
	unsigned at;
	int differs;
	int error;

	error = gm_known_new(&known);
	CHECK(error == 0);
	memset(&message, 0, sizeof(message));
	mb_item_init(&message.item);
	message.id = id;
	message.item.subject = id;

	(void)snprintf(id, sizeof(id), "k");
	gm_known_put(known, &message, 10);
	error = gm_known_take(known, "k", 10, &taken);
	CHECK(error == 0);
	gm_message_clear(&taken);
	error = gm_known_take(known, "k", 11, &taken);
	CHECK(error == ENOENT);

	for (at = 0U; at < 1200U; at++) {
		(void)snprintf(id, sizeof(id), "m%u", at);
		gm_known_put(known, &message, 1);
	}
	for (at = 0U; at < 1200U; at++) {
		(void)snprintf(id, sizeof(id), "m%u", at);
		error = gm_known_take(known, id, 1, &taken);
		if (at < 200U) {
			CHECK(error == ENOENT);
			continue;
		}
		CHECK(error == 0);
		differs = strcmp(taken.item.subject, id);
		CHECK(differs == 0);
		gm_message_clear(&taken);
	}

	error = pthread_create(&threads[0], NULL, known_work, known);
	CHECK(error == 0);
	error = pthread_create(&threads[1], NULL, known_work, known);
	CHECK(error == 0);
	(void)pthread_join(threads[0], NULL);
	(void)pthread_join(threads[1], NULL);
	gm_known_free(known);
}

/* 10,000 puts and takes over ids both threads use; a copy is always whole. */
static void *
known_work(
	void *context)
{
	struct gm_message message;
	struct gm_message taken;
	char id[32];
	unsigned at;
	int differs;
	int error;

	memset(&message, 0, sizeof(message));
	mb_item_init(&message.item);
	message.id = id;
	message.item.subject = id;
	for (at = 0U; at < 10000U; at++) {
		(void)snprintf(id, sizeof(id), "t%u", at % 1500U);
		gm_known_put(context, &message, (int64_t)at);
		(void)snprintf(id, sizeof(id), "t%u", (at * 7U) % 1500U);
		error = gm_known_take(context, id, 0, &taken);
		if (error != 0)
			continue;
		differs = strcmp(taken.id, taken.item.subject);
		CHECK(differs == 0);
		differs = strcmp(taken.id, id);
		CHECK(differs == 0);
		gm_message_clear(&taken);
	}
	return NULL;
}

/* Has the adapter write one message into a file. */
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

/* The file holds size bytes of the fake's made message and no more. */
static void
check_body(
	int output,
	size_t size)
{
	unsigned char *bytes;
	struct stat status;
	ssize_t got;
	size_t at;
	int result;

	result = fstat(output, &status);
	CHECK(result == 0);
	CHECK((size_t)status.st_size == size);
	bytes = malloc(size + 1U);
	CHECK(bytes != NULL);
	got = pread(output, bytes, size + 1U, 0);
	CHECK(got == (ssize_t)size);
	for (at = 0U; at < size; at++)
		CHECK(bytes[at] == (unsigned char)((at * 31U + 7U) % 256U));
	free(bytes);
}

/* A file of the test, already holding more than the next message. */
static int
scratch_file(
	struct mail_env *env)
{
	char path[1024];
	char junk[4096];
	ssize_t put;
	unsigned at;
	int fd;

	(void)snprintf(path, sizeof(path), "%s/out", env->directory);
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	CHECK(fd >= 0);
	memset(junk, 'j', sizeof(junk));
	for (at = 0U; at < 32U; at++) {
		put = write(fd, junk, sizeof(junk));
		CHECK(put == (ssize_t)sizeof(junk));
	}
	return fd;
}

/* The unfinished replies left in the account's directory. */
static size_t
raw_files(
	struct mail_env *env)
{
	struct dirent *entry;
	DIR *directory;
	size_t count;
	int differs;

	directory = opendir(env->directory);
	CHECK(directory != NULL);
	count = 0U;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		differs = strncmp(entry->d_name, "raw.", 4U);
		if (differs == 0)
			count++;
	}
	(void)closedir(directory);
	return count;
}

/* Messages of many sizes come out as they were, whatever way the reply is written. */
static void
test_bodies(void)
{
	static const size_t sizes[] = { 1U, 2U, 3U, 49152U, 49153U, 5U * 1024U * 1024U };
	static const char *const styles[] = { "plain", "padded", "escaped", "last", "nested" };
	struct mail_env env;
	char *data;
	char id[64];
	char extra[128];
	struct stat status;
	size_t size_at;
	size_t style_at;
	unsigned kind;
	int result;
	int fd;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	for (size_at = 0U; size_at < sizeof(sizes) / sizeof(sizes[0]); size_at++) {
		for (style_at = 0U; style_at < sizeof(styles) / sizeof(styles[0]); style_at++) {
			(void)snprintf(id, sizeof(id), "b%zu-%s", size_at, styles[style_at]);
			(void)snprintf(extra, sizeof(extra), ",\"raw_size\":%zu,\"raw_style\":\"%s\"", sizes[size_at], styles[style_at]);
			data_message(data, DATA_ROOM, id, "\"INBOX\"", g_now, extra);
		}
	}
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "bodies");

	for (size_at = 0U; size_at < sizeof(sizes) / sizeof(sizes[0]); size_at++) {
		for (style_at = 0U; style_at < sizeof(styles) / sizeof(styles[0]); style_at++) {
			(void)snprintf(id, sizeof(id), "b%zu-%s", size_at, styles[style_at]);
			fd = scratch_file(&env);
			kind = body_call(&env, id, fd);
			if (kind != OL_DONE)
				fprintf(stderr, "body %zu %zu: outcome %u\n", size_at, style_at, kind);
			CHECK(kind == OL_DONE);
			check_body(fd, sizes[size_at]);
			(void)close(fd);
		}
	}
	CHECK(raw_files(&env) == 0U);

	/* A connection cut inside the reply leaves nothing behind. */
	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"/messages/\",\"count\":1},"
		     "\"do\":{\"cut_body\":true}}]", NULL);
	fd = scratch_file(&env);
	kind = body_call(&env, "b3-plain", fd);
	CHECK(kind == OL_BROKEN);
	result = fstat(fd, &status);
	CHECK(result == 0);
	CHECK(status.st_size == 0);
	(void)close(fd);
	CHECK(raw_files(&env) == 0U);
	reset_counts();
	env_close(&env);
}

/* A reply that is not a message, a message gone, a failure: the file is empty. */
static void
test_body_troubles(void)
{
	static const struct {
		const char *id;
		unsigned kind;
	} cases[] = {
		{ "missing", OL_BROKEN },
		{ "cut", OL_BROKEN },
		{ "mark", OL_BROKEN },
		{ "one", OL_BROKEN },
		{ "nothere", OL_MISSING },
		{ "bad id", OL_REFUSED }
	};
	struct mail_env env;
	struct stat status;
	char *data;
	unsigned kind;
	size_t at;
	int result;
	int fd;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_message(data, DATA_ROOM, "missing", "\"INBOX\"", g_now, ",\"raw_style\":\"missing\"");
	data_message(data, DATA_ROOM, "cut", "\"INBOX\"", g_now, ",\"raw_style\":\"cut\",\"raw_size\":4000");
	data_message(data, DATA_ROOM, "mark", "\"INBOX\"", g_now, ",\"raw_b64\":\"QUJD!A\"");
	data_message(data, DATA_ROOM, "one", "\"INBOX\"", g_now, ",\"raw_b64\":\"QUJDR\"");
	data_message(data, DATA_ROOM, "fine", "\"INBOX\"", g_now, ",\"raw_size\":10");
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "body-troubles");

	for (at = 0U; at < sizeof(cases) / sizeof(cases[0]); at++) {
		fd = scratch_file(&env);
		kind = body_call(&env, cases[at].id, fd);
		if (kind != cases[at].kind)
			fprintf(stderr, "body case %zu: outcome %u\n", at, kind);
		CHECK(kind == cases[at].kind);
		result = fstat(fd, &status);
		CHECK(result == 0);
		CHECK(status.st_size == 0);
		(void)close(fd);
	}

	control_call("POST", "/plan", "[{\"when\":{\"method\":\"GET\",\"path\":\"/messages/\",\"count\":null},"
		     "\"do\":{\"status\":500,\"reason\":\"backendError\",\"error_shape\":\"google\",\"retry_after\":120}}]", NULL);
	fd = scratch_file(&env);
	kind = body_call(&env, "fine", fd);
	CHECK(kind == OL_SERVER);
	result = fstat(fd, &status);
	CHECK(result == 0);
	CHECK(status.st_size == 0);
	(void)close(fd);
	CHECK(raw_files(&env) == 0U);
	reset_counts();
	env_close(&env);
}

/* Has the adapter search and commits what it found. */
static unsigned
search_call(
	struct mail_env *env,
	const char *text,
	int64_t serial,
	int *more)
{
	struct ol_outcome outcome;
	struct ol_batch *batch;
	unsigned kind;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	memset(&outcome, 0, sizeof(outcome));
	*more = 0;
	env->remote->search(&env->line, text, serial, batch, more, &outcome);
	kind = outcome.kind;
	ol_outcome_clear(&outcome);
	if (kind == OL_DONE) {
		error = ol_db_commit(env->db, batch);
		CHECK(error == 0);
	}
	ol_batch_free(batch);
	return kind;
}

/* The results kept of a search. */
static size_t
found_count(
	struct mail_env *env,
	int64_t serial)
{
	char prefix[64];
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *after;
	size_t count;
	int error;

	(void)snprintf(prefix, sizeof(prefix), "k/found/%lld/", (long long)serial);
	after = NULL;
	count = 0U;
	for (;;) {
		error = ol_db_next(env->db, prefix, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		CHECK(error == 0);
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;
		count++;
	}
	return count;
}

/* One result of a search, told in a folder; 0 when there is none. */
static int
found_read(
	struct mail_env *env,
	int64_t serial,
	const char *folder_id,
	const char *id,
	struct mb_item *item)
{
	char stream[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	char found[MB_KEY_ROOM + 32];
	void *value;
	size_t length;
	int error;

	error = mb_stream(folder_id, stream);
	CHECK(error == 0);
	error = mb_key(stream, id, key);
	CHECK(error == 0);
	error = mb_found_key(serial, key, found, sizeof(found));
	CHECK(error == 0);
	value = NULL;
	length = 0U;
	error = ol_db_get(env->db, found, &value, &length);
	if (error == ENOENT)
		return 0;
	CHECK(error == 0);
	error = mb_item_read(value, length, item);
	CHECK(error == 0);
	free(value);
	return 1;
}

/* Words of the subject and of the sender, and more than one page's worth. */
static void
test_search(void)
{
	struct mail_env env;
	struct mb_item item;
	struct mj_value *stats;
	const char *last;
	char *data;
	char id[32];
	char extra[256];
	unsigned at;
	unsigned kind;
	int differs;
	int found;
	int more;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	for (at = 0U; at < 3U; at++) {
		(void)snprintf(id, sizeof(id), "a%u", at);
		data_message(data, DATA_ROOM, id, "\"INBOX\"", g_now - (int64_t)at,
			     ",\"headers\":[{\"name\":\"From\",\"value\":\"carol@example.com\"},{\"name\":\"Subject\",\"value\":\"an Apple\"}]");
	}
	for (at = 0U; at < 2U; at++) {
		(void)snprintf(id, sizeof(id), "f%u", at);
		data_message(data, DATA_ROOM, id, "\"INBOX\"", g_now - (int64_t)at,
			     ",\"headers\":[{\"name\":\"From\",\"value\":\"bob@example.com\"},{\"name\":\"Subject\",\"value\":\"hello\"}]");
	}
	for (at = 0U; at < 30U; at++) {
		(void)snprintf(id, sizeof(id), "p%u", at);
		(void)snprintf(extra, sizeof(extra),
			       ",\"headers\":[{\"name\":\"Subject\",\"value\":\"pear %u\"}]", at);
		data_message(data, DATA_ROOM, id, "\"INBOX\"", g_now - (int64_t)at, extra);
	}
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "search");

	kind = search_call(&env, "apple", 1, &more);
	CHECK(kind == OL_DONE);
	CHECK(more == 0);
	CHECK(found_count(&env, 1) == 3U);
	mb_item_init(&item);
	found = found_read(&env, 1, "INBOX", "a1", &item);
	CHECK(found == 1);
	CHECK(item.subject != NULL);
	differs = strcmp(item.subject, "an Apple");
	CHECK(differs == 0);
	CHECK(item.from.address != NULL);
	differs = strcmp(item.from.address, "carol@example.com");
	CHECK(differs == 0);
	mb_item_clear(&item);

	kind = search_call(&env, "from:bob", 2, &more);
	CHECK(kind == OL_DONE);
	CHECK(found_count(&env, 2) == 2U);

	kind = search_call(&env, "pear", 3, &more);
	CHECK(kind == OL_DONE);
	CHECK(more == 1);
	CHECK(found_count(&env, 3) == 25U);

	/* Blank text is refused without a request. */
	reset_counts();
	kind = search_call(&env, " \t\r\n ", 4, &more);
	CHECK(kind == OL_REFUSED);
	CHECK(requests(PATH_LIST) == 0);

	/* The words reach the service as they are written. */
	kind = search_call(&env, "  \xe6\x97\xa5\xe6\x9c\xac \"a b\" \r", 5, &more);
	CHECK(kind == OL_DONE);
	stats = control_get("/data");
	last = ol_json_text(stats, "last_q");
	CHECK(last != NULL);
	differs = strcmp(last, "\xe6\x97\xa5\xe6\x9c\xac \"a b\"");
	CHECK(differs == 0);
	mj_free(stats);
	env_close(&env);
}

/* A result is told in the first folder it is in. */
static void
test_search_places(void)
{
	struct mail_env env;
	struct mb_item item;
	char *data;
	unsigned kind;
	int found;
	int more;

	data = malloc(DATA_ROOM);
	CHECK(data != NULL);
	data_begin(data, DATA_ROOM);
	data_message(data, DATA_ROOM, "tri1", "\"INBOX\",\"Label_7\"", g_now, "");
	data_message(data, DATA_ROOM, "tri2", "\"Label_7\"", g_now - 1, "");
	data_message(data, DATA_ROOM, "tri3", "\"STARRED\"", g_now - 2, "");
	data_end(data, DATA_ROOM);
	serve(data);
	free(data);
	env_open(&env, "search-places");
	folders_call(&env, OL_DONE);

	kind = search_call(&env, "s", 9, &more);
	CHECK(kind == OL_DONE);
	CHECK(found_count(&env, 9) == 3U);
	mb_item_init(&item);
	found = found_read(&env, 9, "INBOX", "tri1", &item);
	CHECK(found == 1);
	mb_item_clear(&item);
	mb_item_init(&item);
	found = found_read(&env, 9, "Label_7", "tri2", &item);
	CHECK(found == 1);
	mb_item_clear(&item);
	mb_item_init(&item);
	found = found_read(&env, 9, "archive", "tri3", &item);
	CHECK(found == 1);
	mb_item_clear(&item);
	env_close(&env);
}

/* One move of the table: the folder left, the folder gone to and the labels sent (NULL: refused). */
struct move_case {
	const char *from;
	const char *to;
	const char *body;
};

#define ADD(label)		"{\"addLabelIds\":[\"" label "\"]}"
#define OFF(labels)		"{\"removeLabelIds\":[" labels "]}"
#define BOTH(label, labels)	"{\"addLabelIds\":[\"" label "\"],\"removeLabelIds\":[" labels "]}"
#define Q(label)		"\"" label "\""

static const struct move_case move_cases[] = {
	{ "INBOX", "INBOX", ADD("INBOX") },
	{ "INBOX", "TRASH", BOTH("TRASH", Q("INBOX")) },
	{ "INBOX", "SPAM", BOTH("SPAM", Q("INBOX")) },
	{ "INBOX", "Label_7", BOTH("Label_7", Q("INBOX")) },
	{ "INBOX", "archive", OFF(Q("INBOX")) },
	{ "SPAM", "INBOX", BOTH("INBOX", Q("SPAM")) },
	{ "SPAM", "TRASH", BOTH("TRASH", Q("INBOX") "," Q("SPAM")) },
	{ "SPAM", "SPAM", BOTH("SPAM", Q("INBOX")) },
	{ "SPAM", "Label_7", BOTH("Label_7", Q("SPAM")) },
	{ "SPAM", "archive", OFF(Q("INBOX") "," Q("SPAM")) },
	{ "TRASH", "INBOX", BOTH("INBOX", Q("TRASH")) },
	{ "TRASH", "TRASH", BOTH("TRASH", Q("INBOX")) },
	{ "TRASH", "SPAM", BOTH("SPAM", Q("INBOX") "," Q("TRASH")) },
	{ "TRASH", "Label_7", BOTH("Label_7", Q("TRASH")) },
	{ "TRASH", "archive", OFF(Q("INBOX") "," Q("TRASH")) },
	{ "Label_8", "INBOX", BOTH("INBOX", Q("Label_8")) },
	{ "Label_8", "TRASH", BOTH("TRASH", Q("INBOX")) },
	{ "Label_8", "SPAM", BOTH("SPAM", Q("INBOX") "," Q("Label_8")) },
	{ "Label_8", "Label_7", BOTH("Label_7", Q("Label_8")) },
	{ "Label_8", "archive", OFF(Q("INBOX") "," Q("Label_8")) },
	{ "archive", "INBOX", ADD("INBOX") },
	{ "archive", "TRASH", BOTH("TRASH", Q("INBOX")) },
	{ "archive", "SPAM", BOTH("SPAM", Q("INBOX")) },
	{ "archive", "Label_7", ADD("Label_7") },
	{ "archive", "archive", OFF(Q("INBOX")) },
	{ "SENT", "TRASH", ADD("TRASH") },
	{ "DRAFT", "TRASH", ADD("TRASH") },
	{ "SENT", "INBOX", NULL },
	{ "SENT", "SPAM", NULL },
	{ "SENT", "Label_7", NULL },
	{ "SENT", "archive", NULL },
	{ "DRAFT", "INBOX", NULL },
	{ "INBOX", "SENT", NULL },
	{ "INBOX", "DRAFT", NULL }
};

/* The body of the last change the service was asked, and how many there were. */
static void
write_last(
	char *body,
	size_t room,
	size_t *count)
{
	struct mj_value *root;
	struct mj_value *writes;
	struct mj_value *element;
	const char *said;
	const char *type;
	size_t used;
	size_t at;
	int differs;

	root = control_get("/data");
	writes = ol_json_array(root, "writes");
	CHECK(writes != NULL);
	*count = 0U;
	body[0] = '\0';
	for (element = writes->child; element != NULL; element = element->next) {
		said = ol_json_text(element, "body");
		type = ol_json_text(element, "type");
		CHECK(said != NULL && type != NULL);
		differs = strcmp(type, "application/json");
		CHECK(differs == 0);
		/* The layout of the JSON is not part of it; no label has a space. */
		used = 0U;
		for (at = 0U; said[at] != '\0'; at++) {
			if (said[at] == ' ' || said[at] == '\n' || said[at] == '\r' || said[at] == '\t')
				continue;
			CHECK(used + 1U < room);
			body[used] = said[at];
			used++;
		}
		body[used] = '\0';
		(*count)++;
	}
	mj_free(root);
}

/* The labels the service has of a message; 0: it has no such message. */
static int
message_labels(
	const char *id,
	struct gm_message *message)
{
	static char texts[16][64];
	static char *labels[16];
	struct mj_value *root;
	struct mj_value *all;
	struct mj_value *list;
	struct mj_value *element;
	size_t count;

	memset(message, 0, sizeof(*message));
	root = control_get("/data");
	all = ol_json_object(root, "labels");
	CHECK(all != NULL);
	list = ol_json_array(all, id);
	if (list == NULL) {
		mj_free(root);
		return 0;
	}
	count = 0U;
	for (element = list->child; element != NULL; element = element->next) {
		CHECK(count < 16U && element->text != NULL);
		(void)snprintf(texts[count], sizeof(texts[count]), "%s", element->text);
		labels[count] = texts[count];
		count++;
	}
	message->labels = labels;
	message->label_count = count;
	mj_free(root);
	return 1;
}

/* Asks the adapter to move, as change.c does; gives the outcome and its word. */
static unsigned
move_call(
	struct mail_env *env,
	const char *from_id,
	const char *id,
	const char *to_id,
	char *word,
	size_t room)
{
	const struct mb_folder *to;
	struct mb_folder *folders;
	struct ol_outcome outcome;
	char stream[MB_STREAM_ROOM];
	char *new_id;
	size_t count;
	unsigned kind;

	CHECK(mb_stream(from_id, stream) == 0);
	folders = NULL;
	count = 0U;
	CHECK(mb_folders_read(env->db, &folders, &count) == 0);
	to = find_folder(folders, count, to_id);
	CHECK(to != NULL);
	new_id = NULL;
	memset(&outcome, 0, sizeof(outcome));
	env->remote->move(&env->line, stream, id, to, &new_id, &outcome);
	CHECK(new_id == NULL);
	kind = outcome.kind;
	if (word != NULL)
		(void)snprintf(word, room, "%s", outcome.word);
	ol_outcome_clear(&outcome);
	mb_folders_free(folders, count);
	return kind;
}

/* Asks the adapter to mark a message. */
static unsigned
read_call(
	struct mail_env *env,
	const char *id,
	int read)
{
	struct ol_outcome outcome;
	char stream[MB_STREAM_ROOM];
	unsigned kind;

	CHECK(mb_stream("INBOX", stream) == 0);
	memset(&outcome, 0, sizeof(outcome));
	env->remote->read(&env->line, stream, id, read, &outcome);
	kind = outcome.kind;
	ol_outcome_clear(&outcome);
	return kind;
}

/* Checks the folder where finds a message the table has in from. */
static void
where_is(
	struct mail_env *env,
	const char *from_id,
	const char *id,
	const char *expected_id)
{
	struct ol_outcome outcome;
	char stream[MB_STREAM_ROOM];
	char expected[MB_STREAM_ROOM];
	char now[MB_STREAM_ROOM];
	int differs;

	CHECK(mb_stream(from_id, stream) == 0);
	CHECK(mb_stream(expected_id, expected) == 0);
	memset(&outcome, 0, sizeof(outcome));
	env->remote->where(&env->line, stream, id, now, &outcome);
	CHECK(outcome.kind == OL_DONE);
	differs = strcmp(now, expected);
	if (differs != 0)
		fprintf(stderr, "where from %s: expected %s\n", from_id, expected_id);
	CHECK(differs == 0);
	ol_outcome_clear(&outcome);
}

/* Marking read and unread changes the label UNREAD. */
static void
test_read_flag(void)
{
	static char data[DATA_ROOM];
	struct mail_env env;
	struct gm_message message;
	char body[256];
	size_t count;

	data_begin(data, sizeof(data));
	data_message(data, sizeof(data), "v1", "\"INBOX\",\"UNREAD\"", OLD_DATE, "");
	data_end(data, sizeof(data));
	serve(data);
	env_open(&env, "v1");
	folders_call(&env, OL_DONE);

	CHECK(read_call(&env, "v1", 1) == OL_DONE);
	write_last(body, sizeof(body), &count);
	CHECK(count == 1U);
	CHECK(strcmp(body, OFF(Q("UNREAD"))) == 0);
	CHECK(message_labels("v1", &message) != 0);
	CHECK(gm_message_has(&message, "UNREAD") == 0);

	CHECK(read_call(&env, "v1", 0) == OL_DONE);
	write_last(body, sizeof(body), &count);
	CHECK(count == 2U);
	CHECK(strcmp(body, ADD("UNREAD")) == 0);
	CHECK(message_labels("v1", &message) != 0);
	CHECK(gm_message_has(&message, "UNREAD") != 0);

	CHECK(read_call(&env, "none", 1) == OL_MISSING);

	/* A cut answer is not known, though the service made the change. */
	plan("[{\"when\":{\"method\":\"POST\",\"path\":\"/modify$\",\"count\":1},\"do\":{\"cut_after\":true}}]");
	CHECK(read_call(&env, "v1", 1) == OL_UNKNOWN);
	CHECK(message_labels("v1", &message) != 0);
	CHECK(gm_message_has(&message, "UNREAD") == 0);
	env_close(&env);
}

/* Every move of the table sends its labels, and the message is then in the folder. */
static void
test_moves(void)
{
	static char data[DATA_ROOM];
	const struct move_case *one;
	struct mail_env env;
	struct gm_message message;
	char id[32];
	char labels[64];
	char body[256];
	char word[64];
	const char *now;
	size_t before;
	size_t after;
	size_t at;
	unsigned kind;

	data_begin(data, sizeof(data));
	data_end(data, sizeof(data));
	serve(data);
	env_open(&env, "v2");
	folders_call(&env, OL_DONE);

	for (at = 0U; at < sizeof(move_cases) / sizeof(move_cases[0]); at++) {
		one = &move_cases[at];
		(void)snprintf(id, sizeof(id), "m%zu", at);
		labels[0] = '\0';
		if (strcmp(one->from, "archive") != 0)
			(void)snprintf(labels, sizeof(labels), "\"%s\"", one->from);
		put_change(id, labels, OLD_DATE);
		write_last(body, sizeof(body), &before);
		kind = move_call(&env, one->from, id, one->to, word, sizeof(word));
		write_last(body, sizeof(body), &after);
		if (one->body == NULL) {
			CHECK(kind == OL_REFUSED);
			CHECK(strcmp(word, "refused") == 0);
			CHECK(after == before);
			continue;
		}
		if (kind != OL_DONE || after != before + 1U || strcmp(body, one->body) != 0)
			fprintf(stderr, "move %zu %s to %s: outcome %u body %s\n", at, one->from, one->to, kind, body);
		CHECK(kind == OL_DONE);
		CHECK(after == before + 1U);
		CHECK(strcmp(body, one->body) == 0);
		CHECK(message_labels(id, &message) != 0);
		CHECK(gm_message_in(&message, one->to) != 0);

		/* A message the table had in the archive stays there with a label of the user's. */
		now = one->to;
		if (strcmp(one->from, "archive") == 0 && strcmp(one->to, "Label_7") == 0)
			now = "archive";
		where_is(&env, one->from, id, now);
	}
	env_close(&env);
}

/* Where a message is, when it has more than one label or is not where the table has it. */
static void
test_where(void)
{
	static char data[DATA_ROOM];
	struct mail_env env;
	struct ol_outcome outcome;
	char stream[MB_STREAM_ROOM];
	char now[MB_STREAM_ROOM];

	data_begin(data, sizeof(data));
	data_message(data, sizeof(data), "w1", "\"INBOX\",\"TRASH\"", OLD_DATE, "");
	data_message(data, sizeof(data), "w2", "\"INBOX\",\"SPAM\"", OLD_DATE, "");
	data_message(data, sizeof(data), "w3", "\"Label_7\",\"INBOX\"", OLD_DATE, "");
	data_message(data, sizeof(data), "w4", "\"SENT\",\"DRAFT\"", OLD_DATE, "");
	data_message(data, sizeof(data), "w5", "\"Label_7\",\"Label_8\"", OLD_DATE, "");
	data_message(data, sizeof(data), "w6", "", OLD_DATE, "");
	data_message(data, sizeof(data), "w7", "\"IMPORTANT\"", OLD_DATE, "");
	data_message(data, sizeof(data), "w8", "\"Label_7\",\"TRASH\"", OLD_DATE, "");
	data_message(data, sizeof(data), "w9", "\"Label_7\",\"SPAM\"", OLD_DATE, "");
	data_end(data, sizeof(data));
	serve(data);
	env_open(&env, "v3");
	folders_call(&env, OL_DONE);

	where_is(&env, "Label_7", "w1", "TRASH");
	where_is(&env, "Label_7", "w2", "SPAM");
	where_is(&env, "SPAM", "w3", "INBOX");
	where_is(&env, "Label_7", "w3", "Label_7");
	where_is(&env, "Label_7", "w8", "TRASH");
	where_is(&env, "Label_7", "w9", "SPAM");
	where_is(&env, "INBOX", "w4", "DRAFT");
	where_is(&env, "INBOX", "w5", "Label_8");
	where_is(&env, "Label_7", "w5", "Label_7");
	where_is(&env, "INBOX", "w6", "archive");
	where_is(&env, "INBOX", "w7", "archive");
	where_is(&env, "archive", "w6", "archive");

	CHECK(mb_stream("INBOX", stream) == 0);
	memset(&outcome, 0, sizeof(outcome));
	env.remote->where(&env.line, stream, "none", now, &outcome);
	CHECK(outcome.kind == OL_MISSING);
	ol_outcome_clear(&outcome);
	env_close(&env);
}

/* The same move again is done; a move into a label the service lost is refused. */
static void
test_move_again(void)
{
	static char data[DATA_ROOM];
	struct mail_env env;
	char word[64];

	data_begin(data, sizeof(data));
	data_message(data, sizeof(data), "a1", "\"INBOX\"", OLD_DATE, "");
	data_end(data, sizeof(data));
	serve(data);
	env_open(&env, "v4");
	folders_call(&env, OL_DONE);

	CHECK(move_call(&env, "INBOX", "a1", "Label_7", NULL, 0U) == OL_DONE);
	CHECK(move_call(&env, "INBOX", "a1", "Label_7", NULL, 0U) == OL_DONE);
	change("{\"op\":\"label_remove\",\"id\":\"Label_7\"}");
	CHECK(move_call(&env, "INBOX", "a1", "Label_7", word, sizeof(word)) == OL_REFUSED);
	CHECK(strcmp(word, "refused") == 0);
	env_close(&env);
}
