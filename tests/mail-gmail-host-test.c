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
static int64_t requests(const char *key);
static int64_t label_requests(void);
static void append(char *data, size_t room, const char *text);
static void test_example(void);
static void test_unread(void);
static void test_nesting(void);
static void test_again(void);
static void test_failures(void);
static void test_refusals(void);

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
	CHECK(can == (MB_CAN_MOVE | MB_CAN_SEARCH));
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
