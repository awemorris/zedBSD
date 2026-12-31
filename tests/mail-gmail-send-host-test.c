/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of sending with Mail's Gmail adapter (mailsync/gmail-send.c): the
 * real queue of libonline, the changes of mailsync/change.c, the rules of
 * mailsync/send.c, accountd-fake and tests/online-fake/{server.py,gmail.py},
 * in one process.
 *
 * What the fake service counts as sent is what would reach the receivers; it
 * must never be two unless the user chose to send again.  W1 to W6 are the
 * cases of the adapter, W7 a draft the user sends elsewhere; K1 kills the
 * sender at every step, in a child that is this program run again.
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
#include "userland/desktop/mailsync/gmail.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/remote.h"
#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mailsync/waiting.h"

#include <arpa/inet.h>
#include <dirent.h>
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

/* A Message-ID with a quote and a plus, which a search has to encode. */
#define LETTER_MID	"<one'two+three@example.invalid>"

/* The Message-ID of the mail a reply answers, and that mail at the service. */
#define ORIGINAL_MID	"<original+mail@example.invalid>"
#define ORIGINAL_THREAD	"t0001"

/* The largest message Gmail takes. */
#define SEND_MAX	36700160U

/* The attachment of the message of W1. */
#define ATTACHMENT	(2U * 1048576U)

#define CREATE_PATH	"/drafts$"
#define SEND_PATH	"/drafts/send$"
#define SEND_KEY	"POST /gmail/v1/users/me/drafts/send"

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

/* What the service counts: what reached the receivers, and what is left. */
struct counts {
	int delivered;
	int drafts_left;
	int drafts_made;
	int deletes;
	int sends;		/* requests to send a draft, those refused by a fault too */
	int64_t requests;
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

/* A reply, whose In-Reply-To goes on over two lines. */
static const char g_reply[] =
	"From: me@example.invalid\r\n"
	"To: a@example.invalid\r\n"
	"Subject: Re: talk\r\n"
	"Message-ID: " LETTER_MID "\r\n"
	"In-Reply-To:\r\n"
	" " ORIGINAL_MID "\r\n"
	"References: " ORIGINAL_MID "\r\n"
	"MIME-Version: 1.0\r\n"
	"Content-Type: text/plain; charset=utf-8\r\n"
	"\r\n"
	"body\r\n";

/* The mailbox that holds the mail answered. */
#define ORIGINAL_MAIL \
	"\"messages\":[{\"id\":\"o1\",\"thread\":\"" ORIGINAL_THREAD "\",\"labels\":[\"INBOX\"]," \
	"\"headers\":[{\"name\":\"Message-ID\",\"value\":\"" ORIGINAL_MID "\"}]}]"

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
static void step(void);
static unsigned queue_how(void *context, const struct ol_change *change);
static void queue_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned queue_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void queue_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned queue_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_join(void *context, struct ol_change *earlier, const struct ol_change *later);
static int64_t test_now(void);
static void env_open(struct send_env *env);
static void env_close(struct send_env *env);
static void scenario(struct send_env *env, const char *extra);
static void plan(const char *rules);
static void fault(const char *path, const char *what, int count);
static void queue_letter(struct send_env *env, const void *bytes, size_t length);
static void queue_short(struct send_env *env);
static int waiting_change(struct send_env *env, struct ol_change *change);
static int is_done(struct send_env *env);
static int is_blocked(struct send_env *env, const char *word);
static void drive(struct send_env *env);
static void retry(struct send_env *env, int twice);
static int64_t stat_count(const char *key);
static void counts_take(struct counts *counts);
static int sent_is(const void *bytes, size_t length);
static void sent_thread(char *thread, size_t room);
static int files_left(const struct send_env *env);
static char *attachment_message(size_t *length);
static void accounts_wait(void);
static pid_t child_start(const struct send_env *env, int step_number);
static void test_w1(void);
static void test_w2(void);
static void test_w3(void);
static void test_w4(void);
static void test_w5(void);
static void test_w6(void);
static void test_w7(void);
static void test_k1(void);

/* ----- stop hooks ----- */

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
	openlog("mail-gmail-send-test", 0, LOG_USER);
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
	test_w7();
	test_k1();

	ol_accounts_close(g_accounts);
	printf("mail-gmail-send: all tests passed\n");
	return 0;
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
	char command[2048];
	int length;

	length = snprintf(command, sizeof(command), "{\"op\":\"load\",\"data\":%s}", data);
	CHECK(length > 0 && (size_t)length < sizeof(command));
	control_call("POST", "/change", command, NULL);
	control_call("POST", "/reset", "{}", NULL);
	control_call("POST", "/plan", "[]", NULL);
	/* accountd-fake gives a new token after a 401, so any one is taken. */
	control_call("POST", "/tokens", "{\"valid\":null}", NULL);
}

/* Changes what the service holds. */
static void
change(
	const char *command)
{
	control_call("POST", "/change", command, NULL);
}

/* One step of the sender; the kill test stops at the one asked for. */
static void
step(void)
{
	step_count++;
	if (crash_at != 0 && step_count == crash_at)
		_exit(7);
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
	const char *hosts[1];
	char path[700];
	char base[128];
	char host[64];
	unsigned damaged;
	int error;

	(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u", g_service_port);
	(void)snprintf(host, sizeof(host), "127.0.0.1:%u", g_service_port);
	hosts[0] = host;

	(void)snprintf(path, sizeof(path), "%s/data.db", env->directory);
	damaged = 0U;
	error = ol_db_open(path, OL_DB_WRITE, &env->db, &damaged);
	CHECK(error == 0);
	error = ol_queue_open(env->db, env->directory, 0U, &queue_ops, env, &env->queue);
	CHECK(error == 0);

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

	remote = gm_remote();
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

/* A new account and a new mailbox at the service; extra: more of its data. */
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
	(void)snprintf(data, sizeof(data), "{\"labels\":[]%s%s}",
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

/* Queues one message. */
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
	CHECK(unlink(path) == 0);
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

/* The user's second try of a change that waits for them. */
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

/* How many requests of one kind the service got; key NULL: of all kinds. */
static int64_t
stat_count(
	const char *key)
{
	struct mj_value *root;
	struct mj_value *counts;
	int64_t number;

	root = control_get("/stats");
	number = 0;
	if (key == NULL) {
		CHECK(ol_json_integer(root, "total_requests", &number) == 0);
	} else {
		counts = ol_json_object(root, "counts");
		CHECK(counts != NULL);
		if (mj_get(counts, key) != NULL)
			CHECK(ol_json_integer(counts, key, &number) == 0);
	}
	mj_free(root);
	return number;
}

static void
counts_take(
	struct counts *counts)
{
	struct mj_value *root;
	struct mj_value *value;
	struct mj_value *element;
	const char *method;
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
	value = ol_json_array(root, "writes");
	CHECK(value != NULL);
	for (element = value->child; element != NULL; element = element->next) {
		method = ol_json_text(element, "method");
		CHECK(method != NULL);
		if (strcmp(method, "DELETE") == 0)
			counts->deletes++;
	}
	mj_free(root);
	counts->sends = (int)stat_count(SEND_KEY);
	counts->requests = stat_count(NULL);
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

/* The conversation the sent message went into. */
static void
sent_thread(
	char *thread,
	size_t room)
{
	struct mj_value *root;
	const char *got;

	root = control_get("/data");
	got = ol_json_text(mj_get(root, "sent_threads"), LETTER_MID);
	CHECK(got != NULL);
	(void)snprintf(thread, room, "%s", got);
	mj_free(root);
}

/* The files left over in the account's directory by the sending. */
static int
files_left(
	const struct send_env *env)
{
	struct dirent *entry;
	DIR *directory;
	int left;

	directory = opendir(env->directory);
	CHECK(directory != NULL);
	left = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strncmp(entry->d_name, "draft.", 6U) == 0)
			left++;
	}
	(void)closedir(directory);
	return left;
}

/* A message of words and one attachment of ATTACHMENT bytes. */
static char *
attachment_message(
	size_t *length)
{
	static const char head[] =
		"From: me@example.invalid\r\n"
		"To: a@example.invalid, b@example.invalid, c@example.invalid\r\n"
		"Subject: =?UTF-8?B?5pel5pys6Kqe44Gu5Lu25ZCN?=\r\n"
		"Message-ID: " LETTER_MID "\r\n"
		"MIME-Version: 1.0\r\n"
		"Content-Type: multipart/mixed; boundary=\"cut-here\"\r\n"
		"\r\n"
		"--cut-here\r\n"
		"Content-Type: text/plain; charset=utf-8\r\n"
		"\r\n"
		"body\r\n"
		"--cut-here\r\n"
		"Content-Type: application/octet-stream\r\n"
		"Content-Disposition: attachment; filename=\"a.bin\"\r\n"
		"Content-Transfer-Encoding: base64\r\n"
		"\r\n";
	unsigned char *bytes;
	char *message;
	char *text;
	size_t encoded;
	size_t room;
	size_t used;
	size_t line;
	size_t at;

	bytes = malloc(ATTACHMENT);
	CHECK(bytes != NULL);
	for (at = 0U; at < ATTACHMENT; at++)
		bytes[at] = (unsigned char)(at * 7U + at / 4096U);
	encoded = (ATTACHMENT + 2U) / 3U * 4U + 1U;
	text = malloc(encoded);
	CHECK(text != NULL);
	encoded = ml_base64_encode(bytes, ATTACHMENT, text, encoded);

	room = sizeof(head) + encoded + encoded / 76U * 2U + 64U;
	message = malloc(room);
	CHECK(message != NULL);
	memcpy(message, head, sizeof(head) - 1U);
	used = sizeof(head) - 1U;
	for (at = 0U; at < encoded; at += line) {
		line = encoded - at;
		if (line > 76U)
			line = 76U;
		memcpy(message + used, text + at, line);
		used += line;
		memcpy(message + used, "\r\n", 2U);
		used += 2U;
	}
	used += (size_t)snprintf(message + used, room - used, "--cut-here--\r\n");
	CHECK(used < room);
	free(text);
	free(bytes);
	*length = used;
	return message;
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

/* ----- the cases ----- */

/* A message goes once, byte for byte, and nothing is left behind. */
static void
test_w1(void)
{
	struct send_env env;
	struct counts counts;
	char *message;
	size_t length;

	message = attachment_message(&length);
	scenario(&env, NULL);
	queue_letter(&env, message, length);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(counts.sends == 1);
	CHECK(counts.drafts_left == 0);
	CHECK(counts.drafts_made == 1);
	CHECK(sent_is(message, length));
	CHECK(files_left(&env) == 0);
	env_close(&env);
	free(message);
}

/* The request that makes the draft fails: the message still goes once. */
static void
test_w2(void)
{
	static const char *const faults[] = {
		"\"cut_after\":true",
		"\"status\":500,\"reason\":\"backendError\",\"error_shape\":\"google\"",
		"\"status\":503,\"reason\":\"backendError\",\"error_shape\":\"google\"",
		"\"status\":429,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\",\"retry_after\":1"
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
	static const char *const found[] = { NULL, "\"send_mode\":\"rewrite\"" };
	struct send_env env;
	struct counts counts;
	size_t at;
	int turn;

	/* The sent message is found, by its own Message-ID or the one it had. */
	for (at = 0U; at < sizeof(found) / sizeof(found[0]); at++) {
		scenario(&env, found[at]);
		fault(SEND_PATH, "\"cut_after\":true", 1);
		queue_short(&env);
		drive(&env);
		CHECK(is_done(&env));
		counts_take(&counts);
		CHECK(counts.delivered == 1);
		CHECK(counts.sends == 1);
		CHECK(counts.drafts_left == 0);
		env_close(&env);
	}

	/* It does not show yet: the user is asked, and nothing is sent again. */
	scenario(&env, "\"send_mode\":\"hidden\"");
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
	CHECK(counts.sends == 1);
	CHECK(counts.drafts_made == 1);
	CHECK(counts.deletes == 0);
	change("{\"op\":\"settle_sent\"}");
	retry(&env, 0);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(counts.sends == 1);
	env_close(&env);
}

/* Answers to the send that say less, or that are surely before it. */
static void
test_w4(void)
{
	static const char *const unsure[] = {
		"\"status\":400,\"reason\":\"somethingNew\",\"error_shape\":\"google\"",
		"\"status\":400,\"reason\":\"invalidArgument\",\"message\":\"Invalid value\",\"error_shape\":\"google\"",
		"\"status\":404,\"reason\":\"notFound\",\"error_shape\":\"google\"",
		"\"status\":503,\"reason\":\"backendError\",\"error_shape\":\"google\""
	};
	static const struct {
		const char *what;
		int count;
	} early[] = {
		{ "\"status\":429,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\",\"retry_after\":1", 1 },
		{ "\"status\":401,\"reason\":\"authError\",\"error_shape\":\"google\"", 2 },
		{ "\"status\":403,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\"", 1 },
		{ "\"status\":403,\"reason\":\"userRateLimitExceeded\",\"error_shape\":\"google\"", 1 },
		{ "\"status\":403,\"reason\":\"dailyLimitExceeded\",\"error_shape\":\"google\"", 1 }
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
		CHECK(counts.sends == 1);
		CHECK(counts.deletes == 0);
		env_close(&env);
	}
	for (at = 0U; at < sizeof(early) / sizeof(early[0]); at++) {
		scenario(&env, NULL);
		fault(SEND_PATH, early[at].what, early[at].count);
		queue_short(&env);
		drive(&env);
		CHECK(is_done(&env));
		counts_take(&counts);
		CHECK(counts.delivered == 1);
		CHECK(counts.drafts_left == 0);
		env_close(&env);
	}
}

/* A sure refusal: the draft goes, and a new try is refused again. */
static void
test_w5(void)
{
	static const struct {
		const char *path;
		const char *what;
		const char *word;
	} refusals[] = {
		{ SEND_PATH, "\"status\":400,\"reason\":\"invalidArgument\",\"message\":\"Invalid To header\",\"error_shape\":\"google\"", "address" },
		{ SEND_PATH, "\"status\":400,\"reason\":\"invalidArgument\",\"message\":\"Invalid Bcc header\",\"error_shape\":\"google\"", "address" },
		{ SEND_PATH, "\"status\":400,\"reason\":\"invalidArgument\",\"message\":\"Recipient address required\",\"error_shape\":\"google\"", "address" },
		{ SEND_PATH, "\"status\":413,\"reason\":\"uploadTooLarge\",\"error_shape\":\"google\"", "large" },
		{ CREATE_PATH, "\"status\":413,\"reason\":\"uploadTooLarge\",\"error_shape\":\"google\"", "large" },
		{ CREATE_PATH, "\"status\":400,\"reason\":\"invalidArgument\",\"message\":\"Invalid Cc header\",\"error_shape\":\"google\"", "address" },
		{ CREATE_PATH, "\"status\":400,\"reason\":\"badRequest\",\"error_shape\":\"google\"", "refused" }
	};
	struct send_env env;
	struct counts counts;
	char *large;
	size_t length;
	size_t at;

	for (at = 0U; at < sizeof(refusals) / sizeof(refusals[0]); at++) {
		scenario(&env, NULL);
		fault(refusals[at].path, refusals[at].what, 0);
		queue_short(&env);
		drive(&env);
		CHECK(is_blocked(&env, refusals[at].word));
		counts_take(&counts);
		CHECK(counts.delivered == 0);
		CHECK(counts.drafts_left == 0);
		retry(&env, 0);
		drive(&env);
		CHECK(is_blocked(&env, refusals[at].word));
		counts_take(&counts);
		CHECK(counts.delivered == 0);
		CHECK(counts.drafts_left == 0);
		env_close(&env);
	}

	/* A message one byte over the limit is refused without a request. */
	length = SEND_MAX + 1U;
	large = malloc(length);
	CHECK(large != NULL);
	memcpy(large, g_letter, sizeof(g_letter) - 1U);
	for (at = sizeof(g_letter) - 1U; at < length; at++)
		large[at] = at % 70U == 0U ? '\n' : 'x';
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

/* Replies, a draft taken away at the service, and the user's second send. */
static void
test_w6(void)
{
	struct send_env env;
	struct counts counts;
	struct ol_change waiting;
	char thread[64];
	int64_t next;
	int again;

	/* A reply goes into the conversation of the mail it answers. */
	scenario(&env, ORIGINAL_MAIL);
	queue_letter(&env, g_reply, sizeof(g_reply) - 1U);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	sent_thread(thread, sizeof(thread));
	CHECK(strcmp(thread, ORIGINAL_THREAD) == 0);
	env_close(&env);

	/* Without that mail it goes all the same. */
	scenario(&env, NULL);
	queue_letter(&env, g_reply, sizeof(g_reply) - 1U);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	sent_thread(thread, sizeof(thread));
	CHECK(strcmp(thread, ORIGINAL_THREAD) != 0);
	env_close(&env);

	/* A draft deleted at the service before it went is made again. */
	scenario(&env, NULL);
	fault(SEND_PATH, "\"status\":429,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\",\"retry_after\":1", 1);
	queue_short(&env);
	CHECK(ol_queue_run(env.queue, NULL, &next, &again) == 0);
	CHECK(waiting_change(&env, &waiting) != 0);
	ol_change_clear(&waiting);
	change("{\"op\":\"drafts_drop\"}");
	env_close(&env);
	env_open(&env);
	g_now += 660;
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(counts.drafts_made == 2);
	CHECK(counts.drafts_left == 0);
	env_close(&env);

	/* Knowing it may arrive twice sends it once more. */
	scenario(&env, "\"send_mode\":\"hidden\"");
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
}

/*
 * The answer to the upload is lost, and the user has sent that draft
 * elsewhere meanwhile: it is not uploaded and sent once more.
 */
static void
test_w7(void)
{
	struct send_env env;
	struct counts counts;

	scenario(&env, "\"send_mode\":\"web\"");
	fault(CREATE_PATH, "\"cut_after\":true", 1);
	queue_short(&env);
	drive(&env);
	CHECK(is_done(&env));
	counts_take(&counts);
	CHECK(counts.delivered == 1);
	CHECK(counts.drafts_made == 1);
	CHECK(counts.sends == 0);
	env_close(&env);
}

/*
 * Kills the sender at every step, with a reply that comes, one that is cut,
 * a cut one of a service that does not show the sent message, and drafts the
 * user sends elsewhere.
 */
static void
test_k1(void)
{
	static const char *const names[] = { "reply=comes", "reply=cut", "reply=cut hidden", "upload=cut web" };
	static const char *const modes[] = { NULL, NULL, "\"send_mode\":\"hidden\"", "\"send_mode\":\"web\"" };
	struct send_env env;
	struct counts counts;
	pid_t child;
	int mode;
	int status;
	int completed;
	int steps;
	int n;

	for (mode = 0; mode < 4; mode++) {
		completed = 0;
		steps = 0;
		for (n = 1; n < 200 && completed == 0; n++) {
			scenario(&env, modes[mode]);
			if (mode == 1 || mode == 2)
				fault(SEND_PATH, "\"cut_after\":true", 1);
			if (mode == 3)
				fault(CREATE_PATH, "\"cut_after\":true", 1);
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
			CHECK(counts.drafts_left <= 1);
			CHECK(files_left(&env) == 0);
			env_close(&env);
		}
		CHECK(completed != 0);
		printf("K1 %s: killed at each of %d steps\n", names[mode], steps);
	}
}
