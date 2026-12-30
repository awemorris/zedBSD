/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of sending with Mail's Microsoft Graph adapter
 * (mailsync/graph-send.c): the real queue of libonline, the changes of
 * mailsync/change.c, the rules of mailsync/send.c, accountd-fake and
 * tests/online-fake/{server.py,graph_mail.py}, in one process.
 *
 * What the fake service counts as sent is what would reach the receivers; it
 * must never be two unless the user chose to send again.  W1 to W6 are the
 * cases of the adapter and X1 to X5 those of attachments; K1 kills the sender
 * at every step, in a child that is this program run again.
 *
 * A failed check prints the line alone: no id, name or URL goes to the output.
 */

#include "userland/desktop/libonline/accounts.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/mailer/mail.h"
#include "userland/desktop/mailsync/change.h"
#include "userland/desktop/mailsync/graph.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/remote.h"
#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mailsync/waiting.h"

#include <arpa/inet.h>
#include <openssl/sha.h>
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

/* The clock the sending sees starts here. */
#define TEST_EPOCH	1800000000LL

/* A Message-ID with a quote, which the filter has to double. */
#define LETTER_MID	"<one'two+three@example.invalid>"

/* The largest message one request takes, as graph-send.c has it. */
#define SEND_MAX	2900000U

/* The drafts and Sent folders of the made mailbox. */
#define SEND_FOLDERS \
	"{\"id\":\"F-DR\",\"name\":\"Drafts\",\"well_known\":\"drafts\",\"parent\":null,\"unread\":0}," \
	"{\"id\":\"F-SE\",\"name\":\"Sent Items\",\"well_known\":\"sentitems\",\"parent\":null,\"unread\":0}"

/* A piece of an upload and the most attachments, as graph-attach.c has them. */
#define PIECE		3932160U
#define SUM_MAX		26214400U

/* One attachment of a made message: its name as the header writes it, and as it is. */
struct made_file {
	const char *written;
	const char *name;
	size_t size;
};

/* Two share a name; one name is Japanese. */
static const struct made_file g_files[] = {
	{ "same.bin", "same.bin", 1024U },
	{ "%E6%97%A5%E6%9C%AC%E8%AA%9E.pdf", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e.pdf", 3500000U },
	{ "same.bin", "same.bin", 12U * 1048576U }
};

/* The smaller message of K1: one request and two pieces. */
static const struct made_file g_two_files[] = {
	{ "a.bin", "a.bin", 1024U },
	{ "b.bin", "b.bin", PIECE + 4096U }
};

/* A short message with an encoded subject and three receivers. */
static const char g_letter[] =
	"From: me@example.invalid\r\n"
	"To: a@example.invalid, b@example.invalid, c@example.invalid\r\n"
	"Subject: =?UTF-8?B?5pel5pys6Kqe44Gu5Lu25ZCN?=\r\n"
	"Message-ID: " LETTER_MID "\r\n"
	"MIME-Version: 1.0\r\n"
	"Content-Type: text/plain; charset=utf-8\r\n"
	"\r\n"
	"body\r\n";

/* One account at work: its table, its queue and the line to the service. */
struct send_env {
	char directory[600];
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_session *session;
	struct ol_http *http;
	struct mail_change change;
	void *state;
};

static const char *g_program;
static const char *g_work_directory;
static const char *g_ca_file;
static unsigned g_service_port;
static unsigned g_control_port;
static struct ol_accounts *g_accounts;
static int scenario_number;

/* The wall clock the adapter is told, in seconds. */
static int64_t g_now = TEST_EPOCH;

/* The step counter of the kill test. */
static int step_count;
static int crash_at;

static void sleep_ms(int milliseconds);
static void control_call(const char *method, const char *path, const char *body, char **response);
static struct mj_value *control_get(const char *path);
static void serve(const char *data);
static void change(const char *command);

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
	/* accountd-fake gives a new token after a 401, so any one is taken. */
	control_call("POST", "/tokens", "{\"valid\":null,\"plain_paths\":[\"^/upload/\"]}", NULL);
	free(command);
}

/* Changes what the service holds. */
static void
change(
	const char *command)
{
	control_call("POST", "/change", command, NULL);
}

/* ----- stop hooks ----- */

static void
step(void)
{
	step_count++;
	if (crash_at != 0 && step_count == crash_at)
		_exit(7);
}

void
mail_send_test_stop(
	const char *tag)
{
	(void)tag;
	step();
}

void
ol_test_stop_hook(
	const char *tag)
{
	(void)tag;
	step();
}

/* ----- the queue's operations ----- */

static unsigned
queue_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	return mail_change_how(NULL, change);
}

static void
queue_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct send_env *env = context;

	mail_change_send(&env->change, change, item, length, settle, outcome);
}

static unsigned
queue_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct send_env *env = context;

	return mail_change_probe(&env->change, change, settle, outcome);
}

static void
queue_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct send_env *env = context;

	mail_change_now(&env->change, change, settle, outcome);
}

static int
queue_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	struct send_env *env = context;

	return mail_change_same(&env->change, change, settle);
}

static unsigned
queue_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct send_env *env = context;

	return mail_change_conflict(&env->change, change, settle, outcome);
}

static int
queue_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	(void)context;
	return mail_change_join(NULL, earlier, later);
}

static const struct ol_queue_ops queue_ops = {
	queue_how, queue_send, queue_probe, queue_now, queue_same, queue_conflict, queue_join, NULL
};

/* ----- the account ----- */

static int64_t
test_now(void)
{
	return g_now;
}

/* Opens the account: its table, its queue, a session and the adapter. */
static void
env_open(
	struct send_env *env)
{
	struct ol_session_options options;
	struct ol_service service;
	const struct mail_remote *remote;
	const char *hosts[2];
	char path[700];
	char base[128];
	char host[64];
	char other[64];
	unsigned damaged;
	int error;

	(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/v1.0", g_service_port);
	(void)snprintf(host, sizeof(host), "127.0.0.1:%u", g_service_port);
	(void)snprintf(other, sizeof(other), "localhost:%u", g_service_port);
	hosts[0] = host;
	hosts[1] = other;	/* the session takes both: only the adapter keeps to the base's host */

	(void)snprintf(path, sizeof(path), "%s/data.db", env->directory);
	damaged = 0U;
	error = ol_db_open(path, OL_DB_WRITE, &env->db, &damaged);
	CHECK(error == 0);
	error = ol_queue_open(env->db, env->directory, 0U, &queue_ops, env, &env->queue);
	CHECK(error == 0);

	memset(&service, 0, sizeof(service));
	service.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	service.base = base;
	service.hosts = hosts;
	service.host_count = 2U;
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

	remote = mg_remote();
	error = remote->open(base, &env->state);
	CHECK(error == 0);
	memset(&env->change, 0, sizeof(env->change));
	env->change.remote = remote;
	env->change.line.db = env->db;
	env->change.line.directory = env->directory;
	env->change.line.session = env->session;
	env->change.line.http = env->http;
	env->change.line.state = env->state;
	env->change.line.now = test_now;
}

/* Releases everything env_open made. */
static void
env_close(
	struct send_env *env)
{
	env->change.remote->close(env->state);
	ol_session_stop(env->session);
	ol_http_close(env->http);
	ol_session_close(env->session);
	ol_queue_close(env->queue);
	ol_db_close(env->db);
}

/* A new account and a new mailbox at the service. */
static void
scenario(
	struct send_env *env,
	const char *extra)
{
	char data[1024];
	char path[700];

	scenario_number++;
	memset(env, 0, sizeof(*env));
	g_now = TEST_EPOCH;
	(void)snprintf(env->directory, sizeof(env->directory), "%s/a%d", g_work_directory, scenario_number);
	CHECK(mkdir(env->directory, 0700) == 0);
	(void)snprintf(path, sizeof(path), "%s/incoming", env->directory);
	CHECK(mkdir(path, 0700) == 0);
	(void)snprintf(path, sizeof(path), "%s/payload", env->directory);
	CHECK(mkdir(path, 0700) == 0);
	(void)snprintf(data, sizeof(data), "{\"folders\":[" SEND_FOLDERS "]%s%s}",
		       extra != NULL ? "," : "", extra != NULL ? extra : "");
	serve(data);
	env_open(env);
}

/* Sets the faults of the service. */
static void
plan(
	const char *rules)
{
	control_call("POST", "/plan", rules, NULL);
}

/* A rule for the create or the send requests; count 0: every one. */
static void
fault(
	const char *path,
	const char *what,
	int count)
{
	char rules[512];
	char many[16];

	(void)snprintf(many, sizeof(many), "%d", count);
	(void)snprintf(rules, sizeof(rules),
		       "[{\"when\":{\"method\":\"POST\",\"path\":\"%s\",\"count\":%s},\"do\":{%s}}]",
		       path, count == 0 ? "null" : many, what);
	plan(rules);
}

#define CREATE_PATH	"/me/messages$"
#define SEND_PATH	"/send$"

/* Queues one message and gives its uuid. */
static void
queue_letter(
	struct send_env *env,
	const void *bytes,
	size_t length)
{
	static const char *const receivers[] = { "a@example.invalid", "b@example.invalid", "c@example.invalid" };
	struct mb_letter letter;
	struct ol_change change;
	char path[700];
	char uuid[37];
	unsigned taken;
	size_t done;
	ssize_t wrote;
	int fd;

	memset(&letter, 0, sizeof(letter));
	letter.message_id = LETTER_MID;
	letter.from = "me@example.invalid";
	letter.to = receivers;
	letter.to_count = 3U;
	letter.subject = "test";
	CHECK(mb_change_send(&letter, &change) == 0);
	(void)snprintf(path, sizeof(path), "%s/letter", env->directory);
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	CHECK(fd >= 0);
	for (done = 0U; done < length; done += (size_t)wrote) {
		wrote = write(fd, (const char *)bytes + done, length - done);
		CHECK(wrote > 0);
	}
	CHECK(lseek(fd, 0, SEEK_SET) == 0);
	change.payload_size = length;
	uuid[0] = '\0';
	CHECK(ol_incoming_put(env->directory, &change, fd, uuid) == 0);
	(void)close(fd);
	ol_change_clear(&change);
	taken = 0U;
	CHECK(ol_queue_take(env->queue, &taken) == 0);
	CHECK(taken == 1U);
}

static void
queue_short(
	struct send_env *env)
{
	queue_letter(env, g_letter, sizeof(g_letter) - 1U);
}

/* The one change of the queue: 0 when it is done. */
static int
waiting_change(
	struct send_env *env,
	struct ol_change *change)
{
	memset(change, 0, sizeof(*change));
	return ol_queue_next(env->queue, NULL, 0U, change) == 0;
}

static int
is_done(
	struct send_env *env)
{
	struct ol_change change;
	int there;

	there = waiting_change(env, &change);
	ol_change_clear(&change);
	return there == 0;
}

static int
is_blocked(
	struct send_env *env,
	const char *word)
{
	struct ol_change change;
	int there;
	int matches;

	there = waiting_change(env, &change);
	matches = there != 0 && change.state == OL_CHANGE_BLOCKED && strcmp(change.error, word) == 0;
	ol_change_clear(&change);
	return matches;
}

/*
 * Runs until the change is done or waits for the user, as a resident that is
 * started again every eleven minutes would.
 */
static void
drive(
	struct send_env *env)
{
	struct ol_change change;
	int64_t next;
	int again;
	int there;
	int blocked;
	int turn;

	for (turn = 0; turn < 12; turn++) {
		CHECK(ol_queue_run(env->queue, NULL, &next, &again) == 0);
		there = waiting_change(env, &change);
		blocked = there != 0 && change.state == OL_CHANGE_BLOCKED;
		ol_change_clear(&change);
		if (there == 0 || blocked != 0)
			return;
		env_close(env);
		env_open(env);
		g_now += 660;
	}
}

static void
retry(
	struct send_env *env,
	int twice)
{
	struct ol_change change;

	if (waiting_change(env, &change) != 0)
		CHECK(ol_queue_retry(env->queue, change.seq, twice) == 0);
	ol_change_clear(&change);
}

/* What the service counts: what reached the receivers, and what is left. */
struct counts {
	int delivered;
	int drafts_left;
	int drafts_made;
	int dropped_sent;
	int deletes;
	int creates;
	int64_t requests;
};

static void
counts_take(
	struct counts *counts)
{
	struct mj_value *root;
	struct mj_value *value;
	struct mj_value *element;
	const char *method;
	const char *path;
	int64_t number;

	memset(counts, 0, sizeof(*counts));
	root = control_get("/data");
	value = mj_get(root, "sent");
	CHECK(value != NULL);
	for (element = value->child; element != NULL; element = element->next) {
		CHECK(ol_json_integer(value, element->key, &number) == 0);
		counts->delivered += (int)number;
	}
	CHECK(ol_json_integer(root, "drafts_left", &number) == 0);
	counts->drafts_left = (int)number;
	CHECK(ol_json_integer(root, "drafts_made", &number) == 0);
	counts->drafts_made = (int)number;
	CHECK(ol_json_integer(root, "dropped_sent", &number) == 0);
	counts->dropped_sent = (int)number;
	value = ol_json_array(root, "writes");
	CHECK(value != NULL);
	for (element = value->child; element != NULL; element = element->next) {
		method = ol_json_text(element, "method");
		path = ol_json_text(element, "path");
		CHECK(method != NULL && path != NULL);
		if (strcmp(method, "DELETE") == 0)
			counts->deletes++;
		if (strcmp(method, "POST") == 0 && strcmp(path, "/v1.0/me/messages") == 0)
			counts->creates++;
	}
	mj_free(root);
	root = control_get("/stats");
	CHECK(ol_json_integer(root, "total_requests", &counts->requests) == 0);
	mj_free(root);
}

/* Whether the service got the message byte for byte. */
static int
sent_is(
	const void *bytes,
	size_t length)
{
	struct mj_value *root;
	const char *got;
	char *expected;
	size_t room;
	int same;

	root = control_get("/data");
	got = ol_json_text(mj_get(root, "sent_raw"), LETTER_MID);
	CHECK(got != NULL);
	room = (length + 2U) / 3U * 4U + 1U;
	expected = malloc(room);
	CHECK(expected != NULL);
	(void)ml_base64_encode(bytes, length, expected, room);
	same = strcmp(got, expected) == 0;
	free(expected);
	mj_free(root);
	return same;
}

/* ----- the cases ----- */

static void
test_w1(void)
{
	struct send_env env;
	struct counts counts;

	scenario(&env, NULL);
	queue_short(&env);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(counts.drafts_left == 0);
	CHECK(counts.drafts_made == 1);
	CHECK(counts.creates == 1);
	CHECK(sent_is(g_letter, sizeof(g_letter) - 1U));
	env_close(&env);
}

/* The request that makes the draft fails: the message still goes once. */
static void
test_w2(void)
{
	static const char *const faults[] = {
		"\"cut_after\":true",
		"\"status\":500,\"reason\":\"InternalServerError\"",
		"\"status\":503,\"reason\":\"ServiceUnavailable\"",
		"\"status\":429,\"reason\":\"TooManyRequests\",\"retry_after\":1"
	};
	struct send_env env;
	struct counts counts;
	size_t at;

	for (at = 0U; at < sizeof(faults) / sizeof(faults[0]); at++) {
		scenario(&env, NULL);
		fault(CREATE_PATH, faults[at], 1);
		queue_short(&env);
		drive(&env);
		CHECK(is_done(&env));
		counts_take(&counts);
		CHECK(counts.delivered == 1);
		CHECK(counts.drafts_left == 0);
		CHECK(counts.drafts_made == 1);
		env_close(&env);
	}
}

/* The answer to the send is cut. */
static void
test_w3(void)
{
	struct send_env env;
	struct counts counts;
	int turn;

	/* The draft has become a sent message: it is done by itself. */
	scenario(&env, NULL);
	fault(SEND_PATH, "\"cut_after\":true", 1);
	queue_short(&env);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(counts.drafts_left == 0);
	env_close(&env);

	/* It still looks like a draft: the user is asked, and nothing is sent again. */
	scenario(&env, "\"send_mode\":\"slow\"");
	fault(SEND_PATH, "\"cut_after\":true", 1);
	queue_short(&env);
	drive(&env);
	CHECK(is_blocked(&env, "unknown"));
	for (turn = 0; turn < 5; turn++) {
		retry(&env, 0);
		drive(&env);
		CHECK(is_blocked(&env, "unknown"));
	}
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(counts.deletes == 0);
	change("{\"op\":\"settle_sent\"}");
	retry(&env, 0);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	env_close(&env);

	/* Neither the draft nor the sent copy can be found. */
	scenario(&env, "\"send_mode\":\"lost\"");
	fault(SEND_PATH, "\"cut_after\":true", 1);
	queue_short(&env);
	drive(&env);
	CHECK(is_blocked(&env, "unknown"));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(counts.drafts_made == 1);
	env_close(&env);
}

/* Answers to the send that say less, or that are surely before it. */
static void
test_w4(void)
{
	static const char *const unsure[] = {
		"\"status\":400,\"reason\":\"ErrorSomethingNew\"",
		"\"status\":404,\"reason\":\"ErrorItemNotFound\"",
		"\"status\":503,\"reason\":\"ServiceUnavailable\""
	};
	static const char *const early[] = {
		"\"status\":429,\"reason\":\"TooManyRequests\",\"retry_after\":1",
		"\"status\":401,\"reason\":\"InvalidAuthenticationToken\""
	};
	struct send_env env;
	struct counts counts;
	size_t at;

	for (at = 0U; at < sizeof(unsure) / sizeof(unsure[0]); at++) {
		scenario(&env, NULL);
		fault(SEND_PATH, unsure[at], 1);
		queue_short(&env);
		drive(&env);
		CHECK(is_blocked(&env, "unknown"));
		counts_take(&counts);
		CHECK(counts.delivered == 0);
		CHECK(counts.deletes == 0);
		env_close(&env);
	}
	for (at = 0U; at < sizeof(early) / sizeof(early[0]); at++) {
		scenario(&env, NULL);
		fault(SEND_PATH, early[at], 1);
		queue_short(&env);
		drive(&env);
		CHECK(is_done(&env));
		counts_take(&counts);
		CHECK(counts.delivered == 1);
		env_close(&env);
	}
}

/* A sure refusal: the draft goes, and a new try is refused again. */
static void
test_w5(void)
{
	struct send_env env;
	struct counts counts;

	scenario(&env, NULL);
	fault(SEND_PATH, "\"status\":400,\"reason\":\"ErrorInvalidRecipients\"", 0);
	queue_short(&env);
	drive(&env);
	CHECK(is_blocked(&env, "address"));
	counts_take(&counts);
	CHECK(counts.delivered == 0);
	CHECK(counts.drafts_left == 0);
	CHECK(counts.deletes == 1);
	retry(&env, 0);
	drive(&env);
	CHECK(is_blocked(&env, "address"));
	counts_take(&counts);
	CHECK(counts.delivered == 0);
	CHECK(counts.drafts_left == 0);
	env_close(&env);
}

/* The user's second send, and the size one request takes. */
static void
test_w6(void)
{
	struct send_env env;
	struct counts counts;
	char *large;
	size_t length;
	size_t at;

	/* Knowing it may arrive twice sends it once more. */
	scenario(&env, "\"send_mode\":\"slow\"");
	fault(SEND_PATH, "\"cut_after\":true", 1);
	queue_short(&env);
	drive(&env);
	CHECK(is_blocked(&env, "unknown"));
	retry(&env, 1);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 2);
	env_close(&env);

	/* A message of the limit goes; one byte more is refused without a request. */
	length = SEND_MAX + 1U;
	large = malloc(length);
	CHECK(large != NULL);
	memcpy(large, g_letter, sizeof(g_letter) - 1U);
	for (at = sizeof(g_letter) - 1U; at < length; at++)
		large[at] = at % 70U == 0U ? '\n' : 'x';

	scenario(&env, NULL);
	queue_letter(&env, large, SEND_MAX);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(sent_is(large, SEND_MAX));
	env_close(&env);

	scenario(&env, NULL);
	queue_letter(&env, large, length);
	drive(&env);
	CHECK(is_blocked(&env, "large"));
	counts_take(&counts);
	CHECK(counts.requests == 0);
	CHECK(counts.delivered == 0);
	env_close(&env);
	free(large);
}

/* Runs this program again as a sender stopped at its step. */
static pid_t
child_start(
	const struct send_env *env,
	int step_number)
{
	char step_text[16];
	char time_text[32];
	char port_text[16];
	char control_text[16];
	pid_t child;

	(void)snprintf(step_text, sizeof(step_text), "%d", step_number);
	(void)snprintf(time_text, sizeof(time_text), "%lld", (long long)g_now);
	(void)snprintf(port_text, sizeof(port_text), "%u", g_service_port);
	(void)snprintf(control_text, sizeof(control_text), "%u", g_control_port);
	(void)fflush(NULL);
	child = fork();
	if (child == 0) {
		(void)execl(g_program, g_program, env->directory, g_ca_file, port_text, control_text,
			    step_text, time_text, (char *)NULL);
		_exit(2);
	}
	return child;
}

/*
 * Kills the sender at every step, with a reply that comes, one that is cut,
 * and a cut one of a service that still shows the draft.
 */
static void
test_k1(void)
{
	static const char *const names[] = { "reply=comes", "reply=cut", "reply=cut draft-stays" };
	struct send_env env;
	struct counts counts;
	pid_t child;
	int mode;
	int status;
	int completed;
	int steps;
	int n;

	for (mode = 0; mode < 3; mode++) {
		completed = 0;
		steps = 0;
		for (n = 1; n < 200 && completed == 0; n++) {
			scenario(&env, mode == 2 ? "\"send_mode\":\"slow\"" : NULL);
			if (mode != 0)
				fault(SEND_PATH, "\"cut_after\":true", 1);
			queue_short(&env);
			env_close(&env);
			child = child_start(&env, n);
			CHECK(child > 0 && waitpid(child, &status, 0) == child);
			CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 7 || WEXITSTATUS(status) == 0));
			if (WEXITSTATUS(status) == 0)
				completed = 1;
			else
				steps = n;

			g_now += 100000;
			env_open(&env);
			drive(&env);
			counts_take(&counts);
			CHECK(counts.delivered <= 1);
			CHECK(counts.delivered == 1 || is_blocked(&env, "unknown"));
			CHECK(is_done(&env) || is_blocked(&env, "unknown"));
			CHECK(counts.dropped_sent == 0);
			CHECK(counts.drafts_left <= 1);
			env_close(&env);
		}
		CHECK(completed != 0);
		printf("K1 %s: killed at each of %d steps\n", names[mode], steps);
	}
}

/* ----- messages with attachments ----- */

/* The bytes of one made attachment. */
static unsigned char *
file_bytes(
	const struct made_file *file,
	size_t index)
{
	unsigned char *bytes;
	size_t at;

	bytes = malloc(file->size + 1U);
	CHECK(bytes != NULL);
	for (at = 0U; at < file->size; at++)
		bytes[at] = (unsigned char)(at * 7U + at / 4096U + index);
	return bytes;
}

/*
 * A message of words (and more lines of them when asked), a picture inside
 * the words, and the attachments.
 */
static char *
made_message(
	const struct made_file *files,
	size_t count,
	size_t words,
	size_t *length)
{
	static const char head[] =
		"From: me@example.invalid\r\n"
		"To: a@example.invalid, b@example.invalid, c@example.invalid\r\n"
		"Subject: files\r\n"
		"Message-ID: " LETTER_MID "\r\n"
		"MIME-Version: 1.0\r\n"
		"Content-Type: multipart/mixed; boundary=\"cut-here\"\r\n"
		"\r\n"
		"--cut-here\r\n"
		"Content-Type: text/plain; charset=utf-8\r\n"
		"\r\n"
		"body\r\n";
	static const char picture[] =
		"--cut-here\r\n"
		"Content-Type: image/png\r\n"
		"Content-ID: <picture@example.invalid>\r\n"
		"Content-Disposition: inline\r\n"
		"Content-Transfer-Encoding: base64\r\n"
		"\r\n"
		"iVBORw0KGgo=\r\n";
	unsigned char *bytes;
	char *message;
	char *text;
	size_t room;
	size_t encoded;
	size_t used;
	size_t at;
	size_t line;
	size_t index;

	room = sizeof(head) + sizeof(picture) + words + words / 16U + 1024U;
	for (index = 0U; index < count; index++)
		room += (files[index].size / 3U + 2U) * 4U * 80U / 76U + 512U;
	message = malloc(room);
	CHECK(message != NULL);
	memcpy(message, head, sizeof(head) - 1U);
	used = sizeof(head) - 1U;
	for (at = 0U; at < words; at++) {
		message[used++] = 'w';
		if (at % 70U == 69U) {
			message[used++] = '\r';
			message[used++] = '\n';
		}
	}
	memcpy(message + used, "\r\n", 2U);
	used += 2U;
	memcpy(message + used, picture, sizeof(picture) - 1U);
	used += sizeof(picture) - 1U;

	for (index = 0U; index < count; index++) {
		used += (size_t)snprintf(message + used, room - used,
					 "--cut-here\r\n"
					 "Content-Type: application/octet-stream\r\n"
					 "Content-Disposition: attachment; filename*=UTF-8''%s\r\n"
					 "Content-Transfer-Encoding: base64\r\n"
					 "\r\n",
					 files[index].written);
		bytes = file_bytes(&files[index], index);
		encoded = (files[index].size + 2U) / 3U * 4U + 1U;
		text = malloc(encoded);
		CHECK(text != NULL);
		encoded = ml_base64_encode(bytes, files[index].size, text, encoded);
		for (at = 0U; at < encoded; at += line) {
			line = encoded - at;
			if (line > 76U)
				line = 76U;
			memcpy(message + used, text + at, line);
			used += line;
			memcpy(message + used, "\r\n", 2U);
			used += 2U;
		}
		free(text);
		free(bytes);
	}
	used += (size_t)snprintf(message + used, room - used, "--cut-here--\r\n");
	CHECK(used < room);
	*length = used;
	return message;
}

/* Whether what was sent carries exactly the message's attachments. */
static int
sent_files_are(
	const struct made_file *files,
	size_t count)
{
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *element;
	unsigned char digest[SHA256_DIGEST_LENGTH];
	unsigned char *bytes;
	char hex[SHA256_DIGEST_LENGTH * 2U + 1U];
	char size_text[32];
	size_t index;
	size_t at;
	int same;

	root = control_get("/data");
	list = ol_json_array(mj_get(root, "sent_files"), LETTER_MID);
	CHECK(list != NULL);
	same = 1;
	element = list->child;
	for (index = 0U; index < count && same != 0; index++) {
		if (element == NULL) {
			same = 0;
			break;
		}
		bytes = file_bytes(&files[index], index);
		(void)SHA256(bytes, files[index].size, digest);
		free(bytes);
		for (at = 0U; at < SHA256_DIGEST_LENGTH; at++)
			(void)snprintf(hex + at * 2U, 3U, "%02x", digest[at]);
		(void)snprintf(size_text, sizeof(size_text), "%zu", files[index].size);
		CHECK(element->child != NULL && element->child->next != NULL && element->child->next->next != NULL);
		same = strcmp(element->child->text, files[index].name) == 0 &&
		       strcmp(element->child->next->text, size_text) == 0 &&
		       strcmp(element->child->next->next->text, hex) == 0;
		element = element->next;
	}
	if (element != NULL)
		same = 0;
	mj_free(root);
	return same;
}

/* How many requests of one kind the service got, and whether a credential went to an upload. */
static int64_t
method_count(
	const char *method)
{
	struct mj_value *root;
	struct mj_value *counts;
	struct mj_value *element;
	int64_t total;
	int64_t number;
	size_t length;

	root = control_get("/stats");
	counts = ol_json_object(root, "counts");
	CHECK(counts != NULL);
	length = strlen(method);
	total = 0;
	for (element = counts->child; element != NULL; element = element->next) {
		if (strncmp(element->key, method, length) != 0)
			continue;
		CHECK(ol_json_integer(counts, element->key, &number) == 0);
		total += number;
	}
	mj_free(root);
	return total;
}

static int64_t
upload_auth(void)
{
	struct mj_value *root;
	int64_t number;

	root = control_get("/data");
	CHECK(ol_json_integer(root, "upload_auth", &number) == 0);
	mj_free(root);
	return number;
}

/* A rule for one method and path, from the given request on. */
static void
fault_at(
	const char *method,
	const char *path,
	const char *what,
	int from,
	int count)
{
	char rules[512];

	(void)snprintf(rules, sizeof(rules),
		       "[{\"when\":{\"method\":\"%s\",\"path\":\"%s\",\"from\":%d,\"count\":%d},\"do\":{%s}}]",
		       method, path, from, count, what);
	plan(rules);
}

#define ATTACH_PATH	"/attachments$"
#define SESSION_PATH	"/createUploadSession$"
#define UPLOAD_PATH	"^/upload/"

/*
 * Sends the message of three attachments with one fault and checks that it
 * arrives once with each of them once.
 */
static void
send_files(
	const char *extra,
	const char *method,
	const char *path,
	const char *what,
	int from,
	int count,
	int drafts)
{
	struct send_env env;
	struct counts counts;
	char *message;
	size_t length;

	message = made_message(g_files, 3U, 0U, &length);
	scenario(&env, extra);
	if (what != NULL)
		fault_at(method, path, what, from, count);
	queue_letter(&env, message, length);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(counts.drafts_made == drafts);
	CHECK(counts.drafts_left == 0);
	CHECK(sent_files_are(g_files, 3U));
	CHECK(upload_auth() == 0);
	env_close(&env);
	free(message);
}

/* Attachments of each size go in, each once. */
static void
test_x1(void)
{
	send_files(NULL, NULL, NULL, NULL, 0, 0, 1);
}

/* No credential goes to an upload, and no byte to another host. */
static void
test_x2(void)
{
	struct send_env env;
	struct counts counts;
	char *message;
	size_t length;

	message = made_message(g_files, 3U, 0U, &length);
	scenario(&env, "\"bad_upload_host\":true");
	queue_letter(&env, message, length);
	drive(&env);
	CHECK(!is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 0);
	CHECK(method_count("PUT ") == 0);
	env_close(&env);
	free(message);
}

/* A cut answer does not add an attachment twice. */
static void
test_x3(void)
{
	/* The small one's request, the session's, the one piece that ends a file. */
	send_files(NULL, "POST", ATTACH_PATH, "\"cut_after\":true", 1, 1, 1);
	send_files(NULL, "POST", SESSION_PATH, "\"cut_after\":true", 1, 1, 1);
	send_files(NULL, "PUT", UPLOAD_PATH, "\"cut_after\":true", 1, 1, 1);

	/* A draft that does not hold what it should is made again. */
	send_files("\"rename_once\":true", "POST", SESSION_PATH, "\"cut_before\":true", 1, 1, 2);
}

/* Pieces that fail are sent again, from the start of their file. */
static void
test_x4(void)
{
	send_files(NULL, "PUT", UPLOAD_PATH, "\"cut_before\":true", 3, 2, 1);
	send_files(NULL, "PUT", UPLOAD_PATH, "\"status\":503,\"reason\":\"ServiceUnavailable\"", 3, 2, 1);
	send_files(NULL, "PUT", UPLOAD_PATH, "\"status\":429,\"reason\":\"TooManyRequests\",\"retry_after\":1", 3, 1, 1);
	send_files(NULL, "PUT", UPLOAD_PATH, "\"cut_before\":true", 2, 4, 1);
}

/* What no draft and no attachment can carry asks for nothing. */
static void
test_x5(void)
{
	static const struct made_file many[] = {
		{ "c.bin", "c.bin", SUM_MAX / 2U },
		{ "d.bin", "d.bin", SUM_MAX / 2U + 1U }
	};
	struct send_env env;
	struct counts counts;
	char *message;
	size_t length;
	int turn;

	for (turn = 0; turn < 2; turn++) {
		/* The attachments too large, then the words. */
		if (turn == 0)
			message = made_message(many, 2U, 0U, &length);
		else
			message = made_message(g_two_files, 1U, 3000000U, &length);
		scenario(&env, NULL);
		queue_letter(&env, message, length);
		drive(&env);
		CHECK(is_blocked(&env, "large"));
		counts_take(&counts);
		CHECK(counts.requests == 0);
		CHECK(counts.delivered == 0);
		env_close(&env);
		free(message);
	}
}

/* A list of attachments that goes on at another host is not asked for there. */
static void
test_x6(void)
{
	struct send_env env;
	struct counts counts;
	char extra[160];
	char *message;
	size_t length;

	message = made_message(g_files, 3U, 0U, &length);
	(void)snprintf(extra, sizeof(extra), "\"bad_attach_next\":\"https://localhost:%u/v1.0/elsewhere\"",
		       g_service_port);
	scenario(&env, extra);
	fault_at("POST", ATTACH_PATH, "\"cut_after\":true", 1, 1);
	queue_letter(&env, message, length);
	drive(&env);
	CHECK(!is_done(&env));
	CHECK(method_count("GET /v1.0/elsewhere") == 0);
	counts_take(&counts);
	CHECK(counts.delivered == 0);
	env_close(&env);
	free(message);
}

/* Kills the sender at every step while the attachments go in. */
static void
test_k2(void)
{
	static const char *const names[] = { "files reply=comes", "files attach=cut", "files piece=cut" };
	struct send_env env;
	struct counts counts;
	char *message;
	size_t length;
	pid_t child;
	int mode;
	int completed;
	int steps;
	int status;
	int n;

	message = made_message(g_two_files, 2U, 0U, &length);
	for (mode = 0; mode < 3; mode++) {
		completed = 0;
		steps = 0;
		for (n = 1; n < 200 && completed == 0; n++) {
			scenario(&env, NULL);
			if (mode == 1)
				fault_at("POST", ATTACH_PATH, "\"cut_after\":true", 1, 1);
			if (mode == 2)
				fault_at("PUT", UPLOAD_PATH, "\"cut_after\":true", 2, 1);
			queue_letter(&env, message, length);
			env_close(&env);
			child = child_start(&env, n);
			CHECK(child > 0 && waitpid(child, &status, 0) == child);
			CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 7 || WEXITSTATUS(status) == 0));
			if (WEXITSTATUS(status) == 0)
				completed = 1;
			else
				steps = n;

			g_now += 100000;
			env_open(&env);
			drive(&env);
			counts_take(&counts);
			CHECK(counts.delivered <= 1);
			CHECK(counts.delivered == 1 || is_blocked(&env, "unknown"));
			CHECK(is_done(&env) || is_blocked(&env, "unknown"));
			CHECK(counts.delivered == 0 || sent_files_are(g_two_files, 2U));
			CHECK(counts.dropped_sent == 0);
			CHECK(counts.drafts_left <= 1);
			CHECK(upload_auth() == 0);
			env_close(&env);
		}
		CHECK(completed != 0);
		printf("K1 %s: killed at each of %d steps\n", names[mode], steps);
	}
	free(message);
}

/* Waits for accountd to tell its accounts. */
static void
accounts_wait(void)
{
	struct ol_account list[4];
	unsigned tries;
	int known;
	int error;

	error = ol_accounts_open(NULL, NULL, &g_accounts);
	CHECK(error == 0);
	known = 0;
	for (tries = 0U; tries < 100U && known == 0; tries++) {
		(void)ol_accounts_copy(g_accounts, 0U, list, 4U, &known);
		if (known == 0)
			sleep_ms(50);
	}
	CHECK(known != 0);
}

/*
 * WORKDIR CA SVC_PORT CTRL_PORT runs the tests; with STEP and TIME after
 * them the program is a child of K1, and WORKDIR is its account's directory.
 */
int
main(
	int argc,
	char **argv)
{
	struct send_env env;

	if (argc != 5 && argc != 7) {
		fprintf(stderr, "usage: %s WORKDIR CA SVC_PORT CTRL_PORT [STEP TIME]\n", argv[0]);
		return 2;
	}
	g_program = argv[0];
	g_work_directory = argv[1];
	g_ca_file = argv[2];
	g_service_port = (unsigned)atoi(argv[3]);
	g_control_port = (unsigned)atoi(argv[4]);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	openlog("mail-graph-send-test", 0, LOG_USER);
	accounts_wait();

	/* The child of K1 sends until it is stopped. */
	if (argc == 7) {
		memset(&env, 0, sizeof(env));
		(void)snprintf(env.directory, sizeof(env.directory), "%s", argv[1]);
		g_now = atoll(argv[6]);
		crash_at = atoi(argv[5]);
		env_open(&env);
		drive(&env);
		_exit(0);
	}

	test_w1();
	test_w2();
	test_w3();
	test_w4();
	test_w5();
	test_w6();
	test_k1();
	test_x1();
	test_x2();
	test_x3();
	test_x4();
	test_x5();
	test_x6();
	test_k2();

	ol_accounts_close(g_accounts);
	printf("mail-graph-send: all tests passed\n");
	return 0;
}
