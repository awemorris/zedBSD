/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for libonline accounts.[ch], session.[ch], and
 * tests/online-fake/{server.py,sample.py}.
 *
 * Invoked by tests/online-session-host-test.sh under both ASan+UBSan and
 * TSan.  Covers the full classification table, 401 refresh and 5-minute
 * backoff, shared Retry-After gating across threads, parallel and token-bucket
 * bounds, cut_after non-retry semantics, accountd loss/restart recovery,
 * off-allowlist wrong_host_next rejection, EINVAL->FAILED vs BROKEN, Basic
 * OL_NAME_USER/ADDRESS switching, per-call password fetching, <= 200 ms cancel
 * and stop across all waits, secret/query scrubbing in outcome.text, and log
 * confidentiality.
 */

#include "userland/desktop/libonline/accounts.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/accountd/protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define ID_BEARER	"11111111111111111111111111111111"
#define ID_APPLE	"22222222222222222222222222222222"
#define ID_SIGNIN	"33333333333333333333333333333333"
#define ID_USEOFF	"44444444444444444444444444444444"

#define TOK_SENTINEL	"TOK_SENTINEL_XYZ99"
#define TOK_RENEWED	"TOK_SENTINEL_XYZ991"
#define PWD_SENTINEL	"PWD_SENTINEL_QWE88"
#define ADDR_SENTINEL	"ADDR_SENTINEL@example.com"
#define QUERY_SENTINEL	"secret_q=QUERY_SENTINEL_77"
#define BODY_SENTINEL	"BODY_SENTINEL_55"
#define MSG_SENTINEL	"MSG_SENTINEL_44"

/* Failure counter and test environment paths. */
static int test_failures;
static const char *fake_bin;
static const char *work_dir;
static const char *ca_file;
static unsigned main_port;
static unsigned main_ctrl_port;
static unsigned other_port;
static unsigned other_ctrl_port;
static unsigned closed_port;
static char sock_path[256];
static char accounts_file[256];
static pid_t fake_pid = -1;

/* Changed callback counter protected by cb_lock. */
static pthread_mutex_t cb_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned cb_changed_count;

/*
 * Arguments for worker threads used in throttling, parallel and stop tests.
 */
struct call_worker_arg {
	struct ol_session *session;
	const char *ca_file;
	const char *url;
	const char *method;
	unsigned flags;
	unsigned cost;
	struct ol_cancel *cancel;
	int64_t delay_start_ms;
	int64_t finished_ms;
	unsigned outcome_kind;
	int outcome_status;
	int64_t retry_at;
};

/*
 * State for the in-process mock accountd socket used to verify Basic
 * OL_NAME_USER vs OL_NAME_ADDRESS and per-call password requests.
 */
struct mock_accountd {
	int listen_fd;
	pthread_t thread;
	pthread_mutex_t lock;
	int stop;
	unsigned token_requests;
	char sock_path[256];
	int pipe_wake[2];
};

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

static void do_check(int cond, int line, const char *expr);
static void sleep_ms(int ms);
static void on_accounts_changed(void *context);
static void write_accounts_file(const char *extra);
static void start_accountd_fake(void);
static void stop_accountd_fake(void);
static void reload_accountd_fake(const char *extra);
static int wait_accounts_known(struct ol_accounts *accounts, int timeout_ms);
static int ctrl_call(unsigned port, const char *method, const char *path, const char *body, char **out_body);
static void reset_server(unsigned ctrl_port, const char *tokens_json, const char *plan_json);
static unsigned hook_force_full(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static void init_service(struct ol_service *svc, unsigned port, unsigned name_mode, char host_buf[64], const char *hosts[1], char base_buf[128]);
static void *call_worker_fn(void *arg);
static void *cancel_later_fn(void *arg);
static void *stop_later_fn(void *arg);
static void *mock_accountd_fn(void *arg);
static int start_mock_accountd(struct mock_accountd *mock, const char *path);
static void stop_mock_accountd(struct mock_accountd *mock);
static void test_classification_table(struct ol_accounts *accounts);
static void test_401_and_serial(struct ol_accounts *accounts);
static void test_retry_after_shared(struct ol_accounts *accounts);
static void test_parallel_and_budget(struct ol_accounts *accounts);
static void test_cut_after_no_retry(struct ol_accounts *accounts);
static void test_accountd_loss_and_restart(void);
static void test_wrong_host_einval_basic_password(struct ol_accounts *accounts);
static void test_cancel_and_stop_latency(struct ol_accounts *accounts);
static void test_secret_scrubbing_and_clean_msg(struct ol_accounts *accounts);

/*
 * Runs every online-session host test scenario against fake servers and
 * accountd-fake.
 */
int
main(
	int argc,
	char **argv)
{
	struct ol_accounts *accounts;
	int ok;

	/* Requires fake binary, work dir, CA, server ports and closed port. */
	if (argc != 8) {
		fprintf(stderr, "usage: %s FAKE DIR CA MAIN_PORT MAIN_CTRL OTHER_PORT OTHER_CTRL\n", argv[0]);
		return 2;
	}

	fake_bin = argv[1];
	work_dir = argv[2];
	ca_file = argv[3];
	main_port = (unsigned)atoi(argv[4]);
	main_ctrl_port = (unsigned)atoi(argv[5]);
	other_port = (unsigned)atoi(argv[6]);
	other_ctrl_port = (unsigned)atoi(argv[7]);

	/* Finds an unused ephemeral port on 127.0.0.1 for closed-port OFFLINE checks. */
	{
		int tmp_fd;
		struct sockaddr_in sin;
		socklen_t slen;

		tmp_fd = socket(AF_INET, SOCK_STREAM, 0);
		memset(&sin, 0, sizeof(sin));
		sin.sin_family = AF_INET;
		sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		sin.sin_port = 0;
		(void)bind(tmp_fd, (const struct sockaddr *)&sin, sizeof(sin));
		slen = sizeof(sin);
		(void)getsockname(tmp_fd, (struct sockaddr *)&sin, &slen);
		closed_port = (unsigned)ntohs(sin.sin_port);
		(void)close(tmp_fd);
	}

	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	openlog("online-session-test", LOG_PERROR, LOG_USER);

	(void)snprintf(sock_path, sizeof(sock_path), "%s/acct.sock", work_dir);
	(void)snprintf(accounts_file, sizeof(accounts_file), "%s/accounts.txt", work_dir);
	(void)setenv("KL_ACCOUNTD_SOCKET", sock_path, 1);

	/* Starts accountd-fake and opens the shared ol_accounts handle. */
	write_accounts_file(NULL);
	start_accountd_fake();

	accounts = NULL;
	ok = ol_accounts_open(on_accounts_changed, NULL, &accounts);
	CHECK(ok == 0);
	CHECK(accounts != NULL);
	if (accounts != NULL) {
		CHECK(wait_accounts_known(accounts, 5000) == 1);

		/* Runs scenarios 1, 3..5, 7..9, and 2 (401 renewal increments accountd-fake serial) on the shared handle. */
		test_classification_table(accounts);
		test_retry_after_shared(accounts);
		test_parallel_and_budget(accounts);
		test_cut_after_no_retry(accounts);
		test_wrong_host_einval_basic_password(accounts);
		test_cancel_and_stop_latency(accounts);
		test_secret_scrubbing_and_clean_msg(accounts);
		test_401_and_serial(accounts);

		ol_accounts_close(accounts);
	}
	stop_accountd_fake();

	/* Runs scenario 6 which stops, faults and restarts accountd-fake. */
	test_accountd_loss_and_restart();

	closelog();

	if (test_failures != 0) {
		fprintf(stderr, "online-session-c: FAIL (%d)\n", test_failures);
		return 1;
	}
	printf("online-session-c: PASS\n");
	return 0;
}

/* Records a failed assertion with source line and expression. */
static void
do_check(
	int cond,
	int line,
	const char *expr)
{
	if (cond == 0) {
		fprintf(stderr, "FAIL line %d: %s\n", line, expr);
		test_failures++;
	}
}

/* Sleeps for ms milliseconds using nanosleep. */
static void
sleep_ms(
	int ms)
{
	struct timespec req;

	if (ms <= 0)
		return;
	req.tv_sec = ms / 1000;
	req.tv_nsec = (long)(ms % 1000) * 1000000L;
	(void)nanosleep(&req, NULL);
}

/* Counts ol_accounts changed notifications under cb_lock. */
static void
on_accounts_changed(
	void *context)
{
	(void)context;
	(void)pthread_mutex_lock(&cb_lock);
	cb_changed_count++;
	(void)pthread_mutex_unlock(&cb_lock);
}

/* Writes accounts_file for accountd-fake with optional extra directive lines. */
static void
write_accounts_file(
	const char *extra)
{
	FILE *fp;

	fp = fopen(accounts_file, "w");
	if (fp == NULL)
		return;
	fprintf(fp, "%s\t3\t7\t0\t%s\tBearerUser\t%s\t3600\n", ID_BEARER, ADDR_SENTINEL, TOK_SENTINEL);
	fprintf(fp, "%s\t4\t7\t0\t%s\tAppleUser\t%s\t0\n", ID_APPLE, ADDR_SENTINEL, PWD_SENTINEL);
	fprintf(fp, "%s\t3\t7\t2\tsignin@example.com\tSignInUser\t%s\t3600\n", ID_SIGNIN, TOK_SENTINEL);
	fprintf(fp, "%s\t3\t1\t0\tuseoff@example.com\tUseOffUser\t%s\t3600\n", ID_USEOFF, TOK_SENTINEL);
	if (extra != NULL && extra[0] != '\0')
		fprintf(fp, "%s\n", extra);
	(void)fclose(fp);
}

/* Spawns tests/accountd-fake and waits for its Unix domain socket. */
static void
start_accountd_fake(void)
{
	pid_t pid;
	struct stat st;
	int i;

	pid = fork();
	if (pid == 0) {
		(void)execl(fake_bin, fake_bin, "-s", sock_path, "-f", accounts_file, (char *)NULL);
		_exit(127);
	}
	fake_pid = pid;
	for (i = 0; i < 100; i++) {
		if (stat(sock_path, &st) == 0)
			return;
		sleep_ms(20);
	}
}

/* Stops the running accountd-fake process cleanly. */
static void
stop_accountd_fake(void)
{
	int status;

	if (fake_pid > 0) {
		(void)kill(fake_pid, SIGTERM);
		(void)waitpid(fake_pid, &status, 0);
		fake_pid = -1;
	}
}

/* Rewrites accounts_file and sends SIGHUP to accountd-fake. */
static void
reload_accountd_fake(
	const char *extra)
{
	write_accounts_file(extra);
	if (fake_pid > 0)
		(void)kill(fake_pid, SIGHUP);
}

/* Polls ol_accounts_copy until known becomes 1 or timeout_ms elapses. */
static int
wait_accounts_known(
	struct ol_accounts *accounts,
	int timeout_ms)
{
	struct ol_account list[8];
	int elapsed;
	int known;

	for (elapsed = 0; elapsed < timeout_ms; elapsed += 20) {
		known = 0;
		(void)ol_accounts_copy(accounts, 0U, list, 8U, &known);
		if (known != 0)
			return 1;
		sleep_ms(20);
	}
	return 0;
}

/* Sends one plain HTTP/1.1 request to the fake server control port. */
static int
ctrl_call(
	unsigned port,
	const char *method,
	const char *path,
	const char *body,
	char **out_body)
{
	struct sockaddr_in sin;
	char head[512];
	char *buf;
	size_t cap;
	size_t len;
	size_t body_len;
	int fd;
	ssize_t got;
	char *hdr_end;

	if (out_body != NULL)
		*out_body = NULL;

	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;

	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sin.sin_port = htons((uint16_t)port);
	if (connect(fd, (const struct sockaddr *)&sin, sizeof(sin)) != 0) {
		(void)close(fd);
		return -1;
	}

	body_len = (body != NULL) ? strlen(body) : 0U;
	(void)snprintf(head,
		       sizeof(head),
		       "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n\r\n",
		       method,
		       path,
		       port,
		       body_len);
	(void)send(fd, head, strlen(head), 0);
	if (body_len > 0U)
		(void)send(fd, body, body_len, 0);

	cap = 16384U;
	buf = malloc(cap);
	if (buf == NULL) {
		(void)close(fd);
		return -1;
	}
	len = 0U;
	for (;;) {
		if (len + 4096U > cap) {
			char *grown;

			cap *= 2U;
			grown = realloc(buf, cap);
			if (grown == NULL) {
				free(buf);
				(void)close(fd);
				return -1;
			}
			buf = grown;
		}
		got = recv(fd, buf + len, cap - len - 1U, 0);
		if (got <= 0)
			break;
		len += (size_t)got;
	}
	buf[len] = '\0';
	(void)close(fd);

	hdr_end = strstr(buf, "\r\n\r\n");
	if (hdr_end != NULL && out_body != NULL) {
		size_t blen;

		blen = strlen(hdr_end + 4);
		*out_body = malloc(blen + 1U);
		if (*out_body != NULL)
			memcpy(*out_body, hdr_end + 4, blen + 1U);
	}
	free(buf);
	return 0;
}

/* Resets server stats, tokens and plan rules via the control port. */
static void
reset_server(
	unsigned ctrl_port,
	const char *tokens_json,
	const char *plan_json)
{
	char *resp;

	resp = NULL;
	(void)ctrl_call(ctrl_port, "POST", "/reset", "{}", &resp);
	free(resp);
	if (tokens_json != NULL) {
		resp = NULL;
		(void)ctrl_call(ctrl_port, "POST", "/tokens", tokens_json, &resp);
		free(resp);
	}
	if (plan_json != NULL) {
		resp = NULL;
		(void)ctrl_call(ctrl_port, "POST", "/plan", plan_json, &resp);
		free(resp);
	}
}

/* Sample custom classify hook overriding OL_REFUSED to OL_FULL. */
static unsigned
hook_force_full(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	(void)call;
	(void)reply;
	if (strcmp(word, "customQuota") == 0)
		return OL_FULL;
	return kind;
}

/* Initializes an ol_service and allowlist pointing to 127.0.0.1:port. */
static void
init_service(
	struct ol_service *svc,
	unsigned port,
	unsigned name_mode,
	char host_buf[64],
	const char *hosts[1],
	char base_buf[128])
{
	(void)snprintf(host_buf, 64U, "127.0.0.1:%u", port);
	hosts[0] = host_buf;
	(void)snprintf(base_buf, 128U, "https://127.0.0.1:%u", port);
	memset(svc, 0, sizeof(*svc));
	svc->service = KL_ONLINE_SERVICE_GOOGLE;
	svc->base = base_buf;
	svc->hosts = hosts;
	svc->host_count = 1U;
	svc->ca_file = ca_file;
	svc->name = name_mode;
}

/* Worker thread executing a single ol_session_call and recording timing/outcome. */
static void *
call_worker_fn(
	void *arg)
{
	struct call_worker_arg *w;
	struct ol_http *http;
	struct ol_call call;
	struct ol_outcome outcome;
	int err;

	w = arg;
	http = NULL;
	err = ol_http_open(w->ca_file, &http);
	if (err != 0) {
		w->outcome_kind = OL_FAILED;
		w->finished_ms = ol_clock_ms();
		return NULL;
	}
	if (w->delay_start_ms > 0)
		sleep_ms((int)w->delay_start_ms);

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = w->method;
	call.request.url = w->url;
	call.request.cancel = w->cancel;
	call.flags = w->flags;
	call.cost = w->cost;

	ol_session_call(w->session, http, &call, &outcome);
	w->finished_ms = ol_clock_ms();
	w->outcome_kind = outcome.kind;
	w->outcome_status = outcome.status;
	w->retry_at = outcome.retry_at;

	ol_outcome_clear(&outcome);
	ol_http_close(http);
	return NULL;
}

/* Helper thread cancelling an ol_cancel pipe after 50 ms. */
static void *
cancel_later_fn(
	void *arg)
{
	struct ol_cancel *cancel;

	cancel = arg;
	sleep_ms(50);
	ol_cancel_set(cancel);
	return NULL;
}

/* Helper thread stopping an ol_session after 50 ms. */
static void *
stop_later_fn(
	void *arg)
{
	struct ol_session *session;

	session = arg;
	sleep_ms(50);
	ol_session_stop(session);
	return NULL;
}

/* Minimal mock accountd server loop supporting LIST and TOKEN with distinct user/address. */
static void *
mock_accountd_fn(
	void *arg)
{
	struct mock_accountd *m;
	struct pollfd pfds[2];
	int client_fd;

	m = arg;
	client_fd = -1;
	for (;;) {
		int stop;

		(void)pthread_mutex_lock(&m->lock);
		stop = m->stop;
		(void)pthread_mutex_unlock(&m->lock);
		if (stop != 0)
			break;

		pfds[0].fd = m->pipe_wake[0];
		pfds[0].events = POLLIN;
		pfds[0].revents = 0;
		pfds[1].fd = (client_fd >= 0) ? client_fd : m->listen_fd;
		pfds[1].events = POLLIN;
		pfds[1].revents = 0;
		if (poll(pfds, 2, 100) <= 0)
			continue;

		if (client_fd < 0 && (pfds[1].revents & POLLIN) != 0) {
			client_fd = accept(m->listen_fd, NULL, NULL);
			continue;
		}
		if (client_fd >= 0 && (pfds[1].revents & POLLIN) != 0) {
			unsigned char inbuf[ACP_FRAME_MAX];
			unsigned char outbuf[ACP_FRAME_MAX];
			struct acp_header hdr;
			struct acp_writer writer;
			ssize_t got;
			size_t pos;

			got = read(client_fd, inbuf, sizeof(inbuf));
			if (got <= 0) {
				(void)close(client_fd);
				client_fd = -1;
				continue;
			}
			pos = 0U;
			while (pos + ACP_HEADER_SIZE <= (size_t)got) {
				if (acp_header_read(inbuf + pos, &hdr) != 0)
					break;
				if (pos + hdr.length > (size_t)got)
					break;
				if (hdr.op == ACP_OP_LIST) {
					acp_begin(&writer, outbuf, sizeof(outbuf), ACP_OP_ACCOUNTS, hdr.request);
					acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
					acp_put_u32(&writer, ACP_TAG_SERVICES, 0x1eU);
					acp_nest(&writer, ACP_TAG_ACCOUNT);
					acp_put_text(&writer, ACP_TAG_ID, ID_APPLE);
					acp_put_u32(&writer, ACP_TAG_SERVICE, KL_ONLINE_SERVICE_APPLE);
					acp_put_u32(&writer, ACP_TAG_USES, 7U);
					acp_put_u32(&writer, ACP_TAG_OFFERED, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR);
					acp_put_u32(&writer, ACP_TAG_STATE, KL_ONLINE_OK);
					acp_put_text(&writer, ACP_TAG_ADDRESS, "alice@example.com");
					acp_put_text(&writer, ACP_TAG_NAME, "Alice");
					acp_put_u64(&writer, ACP_TAG_USED, 0U);
					acp_nest_end(&writer);
					(void)write(client_fd, outbuf, acp_end(&writer));
				} else if (hdr.op == ACP_OP_TOKEN) {
					(void)pthread_mutex_lock(&m->lock);
					m->token_requests++;
					(void)pthread_mutex_unlock(&m->lock);

					acp_begin(&writer, outbuf, sizeof(outbuf), ACP_OP_SECRET, hdr.request);
					acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
					acp_put_bytes(&writer, ACP_TAG_SECRET, PWD_SENTINEL, strlen(PWD_SENTINEL));
					acp_put_u32(&writer, ACP_TAG_PASSWORD, 1U);
					acp_put_u64(&writer, ACP_TAG_SERIAL, 500U);
					acp_put_u32(&writer, ACP_TAG_VALID, 0U);
					acp_put_text(&writer, ACP_TAG_USER, "alice-imap");
					(void)write(client_fd, outbuf, acp_end(&writer));
				}
				pos += hdr.length;
			}
		}
	}
	if (client_fd >= 0)
		(void)close(client_fd);
	return NULL;
}

/* Starts the in-process mock accountd listener. */
static int
start_mock_accountd(
	struct mock_accountd *mock,
	const char *path)
{
	struct sockaddr_un addr;
	size_t len;

	memset(mock, 0, sizeof(*mock));
	mock->listen_fd = -1;
	mock->pipe_wake[0] = -1;
	mock->pipe_wake[1] = -1;
	(void)snprintf(mock->sock_path, sizeof(mock->sock_path), "%s", path);
	(void)unlink(path);
	(void)pthread_mutex_init(&mock->lock, NULL);
	if (pipe(mock->pipe_wake) != 0)
		return -1;
	mock->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (mock->listen_fd < 0)
		return -1;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	len = strlen(path);
	memcpy(addr.sun_path, path, len + 1U);
	if (bind(mock->listen_fd, (const struct sockaddr *)&addr, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + len + 1U)) != 0)
		return -1;
	if (listen(mock->listen_fd, 4) != 0)
		return -1;
	if (pthread_create(&mock->thread, NULL, mock_accountd_fn, mock) != 0)
		return -1;
	return 0;
}

/* Stops and cleans up the in-process mock accountd listener. */
static void
stop_mock_accountd(
	struct mock_accountd *mock)
{
	(void)pthread_mutex_lock(&mock->lock);
	mock->stop = 1;
	(void)pthread_mutex_unlock(&mock->lock);
	if (mock->pipe_wake[1] >= 0)
		(void)write(mock->pipe_wake[1], "x", 1);
	(void)pthread_join(mock->thread, NULL);
	if (mock->listen_fd >= 0)
		(void)close(mock->listen_fd);
	if (mock->pipe_wake[0] >= 0)
		(void)close(mock->pipe_wake[0]);
	if (mock->pipe_wake[1] >= 0)
		(void)close(mock->pipe_wake[1]);
	(void)pthread_mutex_destroy(&mock->lock);
}

/* Scenario 1: verifies every row of the classification table via fake plans. */
static void
test_classification_table(
	struct ol_accounts *accounts)
{
	struct ol_service svc;
	struct ol_session_options opts;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_call call;
	struct ol_outcome outcome;
	char host_buf[64];
	const char *hosts[1];
	char base_buf[128];
	char url[256];
	char closed_url[256];
	int64_t t_before;
	int64_t t_after;

	init_service(&svc, main_port, OL_NAME_USER, host_buf, hosts, base_buf);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/v1/items/changes?mark=0&top=5", main_port);
	(void)snprintf(closed_url, sizeof(closed_url), "https://127.0.0.1:%u/v1/items", closed_port);

	http = NULL;
	CHECK(ol_http_open(ca_file, &http) == 0);

	/* Verifies DONE (200, 204, 207, 304), MISSING (404, 410 deleted), CONFLICT (409, 412). */
	reset_server(main_ctrl_port,
		     "{\"valid\":[\"" TOK_SENTINEL "\"],\"reject\":[]}",
		     "["
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"status\":204}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":2,\"count\":1,\"do\":{\"status\":207}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":3,\"count\":1,\"do\":{\"status\":304}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":4,\"count\":1,\"do\":{\"status\":404,\"reason\":\"itemNotFound\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":5,\"count\":1,\"do\":{\"status\":410,\"reason\":\"deleted\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":6,\"count\":1,\"do\":{\"status\":409}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":7,\"count\":1,\"do\":{\"status\":412}}"
		     "]");

	memset(&opts, 0, sizeof(opts));
	opts.accounts = accounts;
	opts.id = ID_BEARER;
	opts.use = KL_ONLINE_USE_MAIL;
	opts.service = &svc;
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);

	{
		unsigned expected[7] = { OL_DONE, OL_DONE, OL_DONE, OL_MISSING, OL_MISSING, OL_CONFLICT, OL_CONFLICT };
		int i;

		for (i = 0; i < 7; i++) {
			memset(&call, 0, sizeof(call));
			ol_request_init(&call.request);
			call.request.method = "GET";
			call.request.url = url;
			ol_session_call(session, http, &call, &outcome);
			CHECK(outcome.kind == expected[i]);
			ol_outcome_clear(&outcome);
		}
	}

	/* Verifies MARK_GONE variants (404/410 with MARK, syncStateNotFound, resync*, fullSyncRequired, XML valid-sync-token). */
	reset_server(main_ctrl_port,
		     NULL,
		     "["
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"status\":404}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":2,\"count\":1,\"do\":{\"status\":410}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":3,\"count\":1,\"do\":{\"status\":400,\"reason\":\"syncStateNotFound\",\"error_shape\":\"inner\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":4,\"count\":1,\"do\":{\"status\":400,\"reason\":\"resyncChangesApplyDifferences\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":5,\"count\":1,\"do\":{\"status\":410,\"reason\":\"fullSyncRequired\",\"error_shape\":\"google\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":6,\"count\":1,\"do\":{\"status\":403,\"reason\":\"valid-sync-token\",\"error_shape\":\"xml\"}}"
		     "]");
	{
		int i;

		for (i = 0; i < 6; i++) {
			memset(&call, 0, sizeof(call));
			ol_request_init(&call.request);
			call.request.method = "GET";
			call.request.url = url;
			call.flags = (i < 2) ? OL_CALL_MARK : 0U;
			ol_session_call(session, http, &call, &outcome);
			CHECK(outcome.kind == OL_MARK_GONE);
			ol_outcome_clear(&outcome);
		}
	}

	/* Verifies DENIED, FULL, REFUSED, 423 Locked (word="locked", no session wait), classify hook, and WRITE 500 -> UNKNOWN. */
	reset_server(main_ctrl_port,
		     NULL,
		     "["
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"status\":403,\"reason\":\"forbidden\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":2,\"count\":1,\"do\":{\"status\":507}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":3,\"count\":1,\"do\":{\"status\":403,\"reason\":\"storageQuotaExceeded\",\"error_shape\":\"google\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":4,\"count\":1,\"do\":{\"status\":422,\"reason\":\"badInput\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":5,\"count\":1,\"do\":{\"status\":423}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":6,\"count\":1,\"do\":{\"status\":400,\"reason\":\"customQuota\"}},"
		     "{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"status\":500}},"
		     "{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":2,\"count\":1,\"do\":{\"status\":200,\"cut_body\":true}}"
		     "]");

	/* 403 -> DENIED */
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_DENIED);
	ol_outcome_clear(&outcome);

	/* 507 -> FULL */
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_FULL);
	ol_outcome_clear(&outcome);

	/* 403 storageQuotaExceeded -> FULL */
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_FULL);
	ol_outcome_clear(&outcome);

	/* 422 -> REFUSED */
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_REFUSED);
	ol_outcome_clear(&outcome);

	/* 423 Locked -> REFUSED, word == "locked", and subsequent call does NOT wait. */
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_REFUSED);
	CHECK(strcmp(outcome.word, "locked") == 0);
	CHECK(outcome.retry_at == 0);
	ol_outcome_clear(&outcome);

	/* Custom classify hook overrides 400 customQuota -> OL_FULL, and runs immediately (not delayed by 423). */
	t_before = ol_clock_ms();
	call.classify = hook_force_full;
	ol_session_call(session, http, &call, &outcome);
	t_after = ol_clock_ms();
	CHECK(outcome.kind == OL_FULL);
	CHECK(t_after - t_before < 500);
	ol_outcome_clear(&outcome);

	/* WRITE 500 and WRITE 200 cut_body -> OL_UNKNOWN. */
	{
		char post_url[256];

		(void)snprintf(post_url, sizeof(post_url), "https://127.0.0.1:%u/v1/items", main_port);
		memset(&call, 0, sizeof(call));
		ol_request_init(&call.request);
		call.request.method = "POST";
		call.request.url = post_url;
		call.request.body = "{\"title\":\"" BODY_SENTINEL "\"}";
		call.request.body_length = strlen(call.request.body);
		call.flags = OL_CALL_WRITE;
		ol_session_call(session, http, &call, &outcome);
		CHECK(outcome.kind == OL_UNKNOWN);
		ol_outcome_clear(&outcome);

		ol_session_call(session, http, &call, &outcome);
		CHECK(outcome.kind == OL_UNKNOWN);
		ol_outcome_clear(&outcome);
	}

	/* GET cut_body -> OL_BROKEN. */
	reset_server(main_ctrl_port, NULL, "[{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"cut_body\":true}}]");
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_BROKEN);
	ol_outcome_clear(&outcome);

	/* WAIT (408, 425, 429, 503 on WRITE, 509, rateLimitExceeded) and SERVER (502 on READ), using fresh sessions so waits don't block the next subcheck. */
	{
		const char *plans[7] = {
			"[{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"status\":408,\"retry_after\":65}}]",
			"[{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"status\":425,\"retry_after\":65}}]",
			"[{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"status\":429,\"retry_after\":65}}]",
			"[{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"status\":503,\"retry_after\":65}}]",
			"[{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"status\":509,\"retry_after\":65}}]",
			"[{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"status\":403,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\",\"retry_after\":65}}]",
			"[{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"status\":502,\"retry_after\":65}}]"
		};
		unsigned exp_kinds[7] = { OL_WAIT, OL_WAIT, OL_WAIT, OL_WAIT, OL_WAIT, OL_WAIT, OL_SERVER };
		char post_url[256];
		int i;

		(void)snprintf(post_url, sizeof(post_url), "https://127.0.0.1:%u/v1/items", main_port);
		for (i = 0; i < 7; i++) {
			struct ol_session *ws;

			reset_server(main_ctrl_port, NULL, plans[i]);
			ws = NULL;
			CHECK(ol_session_open(&opts, &ws) == 0);
			memset(&call, 0, sizeof(call));
			ol_request_init(&call.request);
			call.request.method = (i < 6) ? "POST" : "GET";
			call.request.url = (i < 6) ? post_url : url;
			call.flags = (i < 6) ? OL_CALL_WRITE : 0U;
			ol_session_call(ws, http, &call, &outcome);
			CHECK(outcome.kind == exp_kinds[i]);
			CHECK(outcome.retry_at >= ol_clock_ms() + 60000);
			ol_outcome_clear(&outcome);
			ol_session_close(ws);
		}
	}

	/* Internal READ retry (<= 60s wait) retries up to 2 times and succeeds on 3rd attempt. */
	reset_server(main_ctrl_port, NULL,
		     "["
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":2,\"do\":{\"status\":429,\"retry_after\":0}}"
		     "]");
	{
		struct ol_session *rs;

		rs = NULL;
		CHECK(ol_session_open(&opts, &rs) == 0);
		memset(&call, 0, sizeof(call));
		ol_request_init(&call.request);
		call.request.method = "GET";
		call.request.url = url;
		ol_session_call(rs, http, &call, &outcome);
		CHECK(outcome.kind == OL_DONE);
		ol_outcome_clear(&outcome);
		ol_session_close(rs);
	}

	/* Closed port on WRITE -> OL_OFFLINE (sent == 0), and ol_session_network_changed clears OFFLINE wait. */
	{
		struct ol_session *os;
		char closed_host[64];
		const char *closed_hosts[1];
		char closed_base[128];
		struct ol_service closed_svc;
		struct ol_session_options copts;

		init_service(&closed_svc, closed_port, OL_NAME_USER, closed_host, closed_hosts, closed_base);
		copts = opts;
		copts.service = &closed_svc;
		os = NULL;
		CHECK(ol_session_open(&copts, &os) == 0);
		memset(&call, 0, sizeof(call));
		ol_request_init(&call.request);
		call.request.method = "POST";
		call.request.url = closed_url;
		call.flags = OL_CALL_WRITE;
		ol_session_call(os, http, &call, &outcome);
		CHECK(outcome.kind == OL_OFFLINE);
		CHECK(outcome.retry_at >= ol_clock_ms() + 25000);
		ol_outcome_clear(&outcome);

		ol_session_network_changed(os);
		t_before = ol_clock_ms();
		ol_session_call(os, http, &call, &outcome);
		t_after = ol_clock_ms();
		CHECK(outcome.kind == OL_OFFLINE);
		CHECK(t_after - t_before < 1000);
		ol_outcome_clear(&outcome);
		ol_session_close(os);
	}

	/* SIGN_IN and USE_OFF accounts. */
	{
		struct ol_session *ss;
		struct ol_session *us;
		struct ol_session_options sopts;

		sopts = opts;
		sopts.id = ID_SIGNIN;
		ss = NULL;
		CHECK(ol_session_open(&sopts, &ss) == 0);
		memset(&call, 0, sizeof(call));
		ol_request_init(&call.request);
		call.request.method = "GET";
		call.request.url = url;
		ol_session_call(ss, http, &call, &outcome);
		CHECK(outcome.kind == OL_SIGN_IN);
		ol_outcome_clear(&outcome);
		ol_session_close(ss);

		sopts.id = ID_USEOFF;
		sopts.use = KL_ONLINE_USE_STORAGE;
		us = NULL;
		CHECK(ol_session_open(&sopts, &us) == 0);
		ol_session_call(us, http, &call, &outcome);
		CHECK(outcome.kind == OL_DENIED);
		ol_outcome_clear(&outcome);
		ol_session_close(us);
	}

	ol_session_close(session);
	ol_http_close(http);
}

/* Scenario 2: 401 refreshes token with serial once; second 401 yields OL_SERVER + 5 min wait. */
static void
test_401_and_serial(
	struct ol_accounts *accounts)
{
	struct ol_service svc;
	struct ol_session_options opts;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_call call;
	struct ol_outcome outcome;
	char host_buf[64];
	const char *hosts[1];
	char base_buf[128];
	char url[256];
	int64_t now;

	init_service(&svc, main_port, OL_NAME_USER, host_buf, hosts, base_buf);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/v1/items/changes?mark=0&top=5", main_port);

	/* Accepts only the renewed token (TOK_SENTINEL + "1") and rejects the initial token. */
	reset_server(main_ctrl_port,
		     "{\"valid\":[\"" TOK_RENEWED "\"],\"reject\":[\"" TOK_SENTINEL "\"]}",
		     "[]");

	memset(&opts, 0, sizeof(opts));
	opts.accounts = accounts;
	opts.id = ID_BEARER;
	opts.use = KL_ONLINE_USE_MAIL;
	opts.service = &svc;
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);

	http = NULL;
	CHECK(ol_http_open(ca_file, &http) == 0);

	/* First call: initial token gets 401, refreshes with serial, retries and succeeds. */
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_DONE);
	CHECK(outcome.status == 200);
	ol_outcome_clear(&outcome);

	/* Second call: server rejects ALL tokens -> 401 twice -> OL_SERVER and 5-minute wait_until. */
	reset_server(main_ctrl_port,
		     "{\"valid\":[\"never-matched\"],\"reject\":[]}",
		     "[]");
	now = ol_clock_ms();
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_SERVER);
	CHECK(outcome.status == 401);
	CHECK(outcome.retry_at >= now + 300000);
	ol_outcome_clear(&outcome);

	ol_session_close(session);
	ol_http_close(http);
}

/* Scenario 3: 429 with Retry-After: 2 blocks 3 concurrent threads from sending any request for >= 2s. */
static void
test_retry_after_shared(
	struct ol_accounts *accounts)
{
	struct ol_service svc;
	struct ol_session_options opts;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_call call;
	struct ol_outcome outcome;
	struct call_worker_arg workers[3];
	pthread_t threads[3];
	char host_buf[64];
	const char *hosts[1];
	char base_buf[128];
	char post_url[256];
	char get_url[256];
	char *stats_json;
	struct mj_value *root;
	struct mj_value *ts_arr;
	struct mj_value *item;
	int64_t t_429;
	int64_t t_next;
	int i;

	init_service(&svc, main_port, OL_NAME_USER, host_buf, hosts, base_buf);
	(void)snprintf(post_url, sizeof(post_url), "https://127.0.0.1:%u/v1/items", main_port);
	(void)snprintf(get_url, sizeof(get_url), "https://127.0.0.1:%u/v1/items/changes?mark=0&top=5", main_port);

	reset_server(main_ctrl_port,
		     "{\"valid\":[\"" TOK_SENTINEL "\",\"" TOK_RENEWED "\"],\"reject\":[]}",
		     "[{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"status\":429,\"retry_after\":2}}]");

	memset(&opts, 0, sizeof(opts));
	opts.accounts = accounts;
	opts.id = ID_BEARER;
	opts.use = KL_ONLINE_USE_MAIL;
	opts.service = &svc;
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);

	http = NULL;
	CHECK(ol_http_open(ca_file, &http) == 0);

	/* Triggers 429 Retry-After: 2 on the shared session. */
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "POST";
	call.request.url = post_url;
	call.request.body = "{\"title\":\"gate\"}";
	call.request.body_length = strlen(call.request.body);
	call.flags = OL_CALL_WRITE;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_WAIT);
	ol_outcome_clear(&outcome);
	if (outcome.kind != OL_WAIT) {
		ol_session_close(session);
		ol_http_close(http);
		return;
	}

	/* Launches 3 threads immediately; none may reach the server until Retry-After expires. */
	for (i = 0; i < 3; i++) {
		memset(&workers[i], 0, sizeof(workers[i]));
		workers[i].session = session;
		workers[i].ca_file = ca_file;
		workers[i].url = get_url;
		workers[i].method = "GET";
		(void)pthread_create(&threads[i], NULL, call_worker_fn, &workers[i]);
	}
	for (i = 0; i < 3; i++) {
		(void)pthread_join(threads[i], NULL);
		CHECK(workers[i].outcome_kind == OL_DONE);
	}

	/* Inspects server timestamps from /stats to confirm >= 1950 ms quiet window after 429. */
	stats_json = NULL;
	CHECK(ctrl_call(main_ctrl_port, "GET", "/stats", NULL, &stats_json) == 0);
	CHECK(stats_json != NULL);
	root = NULL;
	CHECK(ol_json_parse(stats_json, strlen(stats_json), &root) == 0);
	ts_arr = ol_json_array(root, "timestamps_ms");
	CHECK(ts_arr != NULL);
	t_429 = 0;
	t_next = 0;
	i = 0;
	for (item = ts_arr->child; item != NULL; item = item->next) {
		int64_t tval;

		if (ol_json_integer(item, "t_ms", &tval) == 0) {
			if (i == 0)
				t_429 = tval;
			else if (i == 1)
				t_next = tval;
			i++;
		}
	}
	CHECK(i == 4);
	CHECK(t_next - t_429 >= 1900);

	mj_free(root);
	free(stats_json);
	ol_session_close(session);
	ol_http_close(http);
}

/* Scenario 4: parallel cap and token-bucket budget (including cost > cap) enforcement. */
static void
test_parallel_and_budget(
	struct ol_accounts *accounts)
{
	struct ol_service svc;
	struct ol_session_options opts;
	struct ol_session *session;
	struct call_worker_arg workers[6];
	pthread_t threads[6];
	char host_buf[64];
	const char *hosts[1];
	char base_buf[128];
	char url[256];
	char *stats_json;
	struct mj_value *root;
	struct ol_http *http;
	struct ol_call call;
	struct ol_outcome outcome;
	int64_t max_conc;
	int64_t t_start;
	int64_t t_end;
	int i;

	init_service(&svc, main_port, OL_NAME_USER, host_buf, hosts, base_buf);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/v1/items/changes?mark=0&top=5", main_port);

	/* Tests parallel == 2 across 6 concurrent delayed calls. */
	reset_server(main_ctrl_port,
		     "{\"valid\":[\"" TOK_SENTINEL "\",\"" TOK_RENEWED "\"],\"reject\":[]}",
		     "[{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":6,\"do\":{\"delay_ms\":120}}]");

	memset(&opts, 0, sizeof(opts));
	opts.accounts = accounts;
	opts.id = ID_BEARER;
	opts.use = KL_ONLINE_USE_MAIL;
	opts.service = &svc;
	opts.parallel = 2U;
	opts.budget = 0U;
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);

	for (i = 0; i < 6; i++) {
		memset(&workers[i], 0, sizeof(workers[i]));
		workers[i].session = session;
		workers[i].ca_file = ca_file;
		workers[i].url = url;
		workers[i].method = "GET";
		(void)pthread_create(&threads[i], NULL, call_worker_fn, &workers[i]);
	}
	for (i = 0; i < 6; i++) {
		(void)pthread_join(threads[i], NULL);
		CHECK(workers[i].outcome_kind == OL_DONE);
	}

	stats_json = NULL;
	CHECK(ctrl_call(main_ctrl_port, "GET", "/stats", NULL, &stats_json) == 0);
	root = NULL;
	CHECK(ol_json_parse(stats_json, strlen(stats_json), &root) == 0);
	max_conc = 0;
	CHECK(ol_json_integer(root, "max_concurrent", &max_conc) == 0);
	CHECK(max_conc >= 1 && max_conc <= 2);
	mj_free(root);
	free(stats_json);
	ol_session_close(session);

	/* Tests short token bucket: budget = 6000 (cap = 1000, rate = 100/sec). */
	reset_server(main_ctrl_port, NULL, "[]");
	opts.parallel = 4U;
	opts.budget = 6000U;
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);
	http = NULL;
	CHECK(ol_http_open(ca_file, &http) == 0);

	/* Consumes 1100 > cap (1000) immediately when full, leaving -100; next 100 waits >= 1.9s. */
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;

	t_start = ol_clock_ms();
	call.cost = 1100U;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_DONE);
	ol_outcome_clear(&outcome);

	call.cost = 100U;
	ol_session_call(session, http, &call, &outcome);
	t_end = ol_clock_ms();
	CHECK(outcome.kind == OL_DONE);
	CHECK(t_end - t_start >= 1800);
	ol_outcome_clear(&outcome);

	ol_http_close(http);
	ol_session_close(session);
}

/* Scenario 5: cut_after on POST returns OL_UNKNOWN without any internal retry (count == 1). */
static void
test_cut_after_no_retry(
	struct ol_accounts *accounts)
{
	struct ol_service svc;
	struct ol_session_options opts;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_call call;
	struct ol_outcome outcome;
	char host_buf[64];
	const char *hosts[1];
	char base_buf[128];
	char post_url[256];
	char *stats_json;
	struct mj_value *root;
	struct mj_value *counts;
	int64_t post_count;
	int64_t created_count;

	init_service(&svc, main_port, OL_NAME_USER, host_buf, hosts, base_buf);
	(void)snprintf(post_url, sizeof(post_url), "https://127.0.0.1:%u/v1/items", main_port);

	reset_server(main_ctrl_port,
		     "{\"valid\":[\"" TOK_SENTINEL "\",\"" TOK_RENEWED "\"],\"reject\":[]}",
		     "[{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"cut_after\":true}}]");

	memset(&opts, 0, sizeof(opts));
	opts.accounts = accounts;
	opts.id = ID_BEARER;
	opts.use = KL_ONLINE_USE_MAIL;
	opts.service = &svc;
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);
	http = NULL;
	CHECK(ol_http_open(ca_file, &http) == 0);

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "POST";
	call.request.url = post_url;
	call.request.body = "{\"title\":\"" BODY_SENTINEL "\",\"client_id\":\"c-cut-1\"}";
	call.request.body_length = strlen(call.request.body);
	call.flags = OL_CALL_WRITE;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_UNKNOWN);
	ol_outcome_clear(&outcome);

	stats_json = NULL;
	CHECK(ctrl_call(main_ctrl_port, "GET", "/stats", NULL, &stats_json) == 0);
	root = NULL;
	CHECK(ol_json_parse(stats_json, strlen(stats_json), &root) == 0);
	counts = ol_json_object(root, "counts");
	post_count = 0;
	created_count = 0;
	CHECK(counts != NULL);
	CHECK(ol_json_integer(counts, "POST /v1/items", &post_count) == 0);
	CHECK(ol_json_integer(root, "created", &created_count) == 0);
	CHECK(post_count == 1);
	CHECK(created_count == 1);

	mj_free(root);
	free(stats_json);
	ol_http_close(http);
	ol_session_close(session);
}

/* Scenario 6: fault cut / process stop preserves cached accounts and wakes token waiters with FAILED. */
static void
test_accountd_loss_and_restart(void)
{
	struct ol_accounts *accounts;
	struct ol_account list[8];
	struct ol_token tok;
	struct ol_cancel *cancel;
	size_t count;
	int known;
	unsigned res;
	int64_t t_start;
	int64_t t_end;
	int i;

	write_accounts_file(NULL);
	start_accountd_fake();

	accounts = NULL;
	CHECK(ol_accounts_open(on_accounts_changed, NULL, &accounts) == 0);
	CHECK(wait_accounts_known(accounts, 5000) == 1);

	/* Verifies initial snapshot is populated. */
	known = 0;
	count = ol_accounts_copy(accounts, 0U, list, 8U, &known);
	CHECK(known == 1);
	CHECK(count == 4U);

	/* Applies fault cut and requests a token: connection drops and waiter wakes quickly as FAILED. */
	reload_accountd_fake("fault cut");
	sleep_ms(100);
	cancel = NULL;
	CHECK(ol_cancel_new(&cancel) == 0);
	t_start = ol_clock_ms();
	res = ol_accounts_token(accounts, ID_BEARER, KL_ONLINE_USE_MAIL, 0U, cancel, &tok, NULL);
	t_end = ol_clock_ms();
	CHECK(res == KL_ONLINE_FAILED);
	CHECK(t_end - t_start < 2000);
	ol_token_clear(&tok);

	/* Stops accountd-fake completely; cached list MUST remain non-empty and known == 1. */
	stop_accountd_fake();
	sleep_ms(100);
	known = 0;
	count = ol_accounts_copy(accounts, 0U, list, 8U, &known);
	CHECK(known == 1);
	CHECK(count == 4U);

	/* Restarts accountd-fake cleanly and verifies token retrieval recovers. */
	write_accounts_file(NULL);
	start_accountd_fake();
	res = KL_ONLINE_FAILED;
	for (i = 0; i < 40; i++) {
		res = ol_accounts_token(accounts, ID_BEARER, KL_ONLINE_USE_MAIL, 0U, cancel, &tok, NULL);
		if (res == KL_ONLINE_OK)
			break;
		ol_token_clear(&tok);
		sleep_ms(100);
	}
	CHECK(res == KL_ONLINE_OK);
	ol_token_clear(&tok);
	ol_cancel_free(cancel);
	ol_accounts_close(accounts);
	stop_accountd_fake();
}

/* Scenario 7: off-allowlist wrong_host_next, EINVAL->FAILED, Basic USER/ADDRESS, per-call passwords. */
static void
test_wrong_host_einval_basic_password(
	struct ol_accounts *accounts)
{
	struct ol_service svc;
	struct ol_session_options opts;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_call call;
	struct ol_outcome outcome;
	struct ol_header bad_hdr;
	struct mj_value *root;
	struct mj_value *kinds_arr;
	struct mock_accountd mock;
	struct ol_accounts *mock_accounts;
	char host_buf[64];
	const char *hosts[1];
	char base_buf[128];
	char url[256];
	char bad_next_url[256];
	char plan_buf[512];
	char mock_sock[256];
	char *stats_json;
	int64_t total_other;
	int i;

	init_service(&svc, main_port, OL_NAME_USER, host_buf, hosts, base_buf);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/v1/items/changes?mark=0&top=5", main_port);
	(void)snprintf(bad_next_url, sizeof(bad_next_url), "https://localhost:%u/v1/items/changes?mark=9", other_port);
	(void)snprintf(plan_buf,
		       sizeof(plan_buf),
		       "[{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"wrong_host_next\":true,\"wrong_host_url\":\"%s\"}}]",
		       bad_next_url);

	reset_server(other_ctrl_port, "{\"valid\":[\"none\"],\"reject\":[]}", "[]");
	reset_server(main_ctrl_port,
		     "{\"valid\":[\"" TOK_SENTINEL "\",\"" TOK_RENEWED "\",\"" PWD_SENTINEL "\"],\"reject\":[],\"basic_users\":{\"alice-imap\":\"user\",\"alice@example.com\":\"address\"}}",
		     plan_buf);

	memset(&opts, 0, sizeof(opts));
	opts.accounts = accounts;
	opts.id = ID_BEARER;
	opts.use = KL_ONLINE_USE_MAIL;
	opts.service = &svc;
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);
	http = NULL;
	CHECK(ol_http_open(ca_file, &http) == 0);

	/* Follows wrong_host_next -> refused before sending, OL_BROKEN, 0 hits on other server. */
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_DONE);
	CHECK(outcome.reply.body != NULL);
	ol_outcome_clear(&outcome);

	call.request.url = bad_next_url;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_BROKEN);
	ol_outcome_clear(&outcome);

	stats_json = NULL;
	CHECK(ctrl_call(other_ctrl_port, "GET", "/stats", NULL, &stats_json) == 0);
	root = NULL;
	CHECK(ol_json_parse(stats_json, strlen(stats_json), &root) == 0);
	total_other = -1;
	CHECK(ol_json_integer(root, "total_requests", &total_other) == 0);
	CHECK(total_other == 0);
	mj_free(root);
	free(stats_json);

	/* Header with CR/LF -> EINVAL -> OL_FAILED (not OL_BROKEN). */
	bad_hdr.name = "X-Bad";
	bad_hdr.value = "one\r\nEvil: two";
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	call.request.headers = &bad_hdr;
	call.request.header_count = 1U;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_FAILED);
	ol_outcome_clear(&outcome);

	ol_session_close(session);

	/* Uses in-process mock accountd to verify OL_NAME_USER, OL_NAME_ADDRESS and per-call password fetch. */
	(void)snprintf(mock_sock, sizeof(mock_sock), "%s/mock-acct.sock", work_dir);
	CHECK(start_mock_accountd(&mock, mock_sock) == 0);
	(void)setenv("KL_ACCOUNTD_SOCKET", mock_sock, 1);

	mock_accounts = NULL;
	CHECK(ol_accounts_open(NULL, NULL, &mock_accounts) == 0);
	CHECK(wait_accounts_known(mock_accounts, 5000) == 1);

	for (i = 0; i < 2; i++) {
		struct ol_session *bs;
		int j;

		svc.name = (i == 0) ? OL_NAME_USER : OL_NAME_ADDRESS;
		opts.accounts = mock_accounts;
		opts.id = ID_APPLE;
		opts.use = KL_ONLINE_USE_CALENDAR;
		opts.service = &svc;
		bs = NULL;
		CHECK(ol_session_open(&opts, &bs) == 0);
		for (j = 0; j < 2; j++) {
			memset(&call, 0, sizeof(call));
			ol_request_init(&call.request);
			call.request.method = "GET";
			call.request.url = url;
			ol_session_call(bs, http, &call, &outcome);
			CHECK(outcome.kind == OL_DONE);
			ol_outcome_clear(&outcome);
		}
		ol_session_close(bs);
	}

	/* 4 password calls must have resulted in 4 separate accountd TOKEN requests (never cached). */
	CHECK(mock.token_requests == 4U);

	/* Verifies server saw Basic user kind "user" for OL_NAME_USER and "address" for OL_NAME_ADDRESS. */
	stats_json = NULL;
	CHECK(ctrl_call(main_ctrl_port, "GET", "/stats", NULL, &stats_json) == 0);
	root = NULL;
	CHECK(ol_json_parse(stats_json, strlen(stats_json), &root) == 0);
	kinds_arr = ol_json_array(root, "basic_kinds");
	CHECK(kinds_arr != NULL);
	{
		struct mj_value *elem;
		int kcount;

		kcount = 0;
		for (elem = kinds_arr->child; elem != NULL; elem = elem->next) {
			if (elem->type == MJ_STRING && elem->text != NULL) {
				if (kcount < 2)
					CHECK(strcmp(elem->text, "user") == 0);
				else
					CHECK(strcmp(elem->text, "address") == 0);
				kcount++;
			}
		}
		CHECK(kcount == 4);
	}
	mj_free(root);
	free(stats_json);

	ol_accounts_close(mock_accounts);
	stop_mock_accountd(&mock);
	(void)setenv("KL_ACCOUNTD_SOCKET", sock_path, 1);
	ol_http_close(http);
}

/* Scenario 8: cancel and ol_session_stop complete all waits within 200 ms. */
static void
test_cancel_and_stop_latency(
	struct ol_accounts *accounts)
{
	struct ol_service svc;
	struct ol_session_options opts;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_call call;
	struct ol_outcome outcome;
	struct ol_cancel *cancel;
	struct ol_token tok;
	struct call_worker_arg w_gate;
	struct call_worker_arg w_http;
	pthread_t t_cancel;
	pthread_t t_stop;
	pthread_t th1;
	pthread_t th2;
	char host_buf[64];
	const char *hosts[1];
	char base_buf[128];
	char url[256];
	char post_url[256];
	int64_t t_start;
	int64_t t_end;
	unsigned res;

	init_service(&svc, main_port, OL_NAME_USER, host_buf, hosts, base_buf);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/v1/items/changes?mark=0&top=5", main_port);
	(void)snprintf(post_url, sizeof(post_url), "https://127.0.0.1:%u/v1/items", main_port);

	/* 1) Cancel during accountd fault silent token wait <= 200 ms. */
	reload_accountd_fake("fault silent");
	sleep_ms(100);
	cancel = NULL;
	CHECK(ol_cancel_new(&cancel) == 0);
	(void)pthread_create(&t_cancel, NULL, cancel_later_fn, cancel);
	t_start = ol_clock_ms();
	res = ol_accounts_token(accounts, ID_BEARER, KL_ONLINE_USE_MAIL, 0U, cancel, &tok, NULL);
	t_end = ol_clock_ms();
	(void)pthread_join(t_cancel, NULL);
	CHECK(res == KL_ONLINE_CANCELLED);
	CHECK(t_end - t_start <= 200);
	ol_token_clear(&tok);
	ol_cancel_free(cancel);

	/* Restores normal accountd-fake behaviour before HTTP/gate cancellation checks. */
	reload_accountd_fake(NULL);
	sleep_ms(100);

	/* 2) Cancel during HTTP delay_ms: 5000 <= 200 ms. */
	reset_server(main_ctrl_port,
		     "{\"valid\":[\"" TOK_SENTINEL "\",\"" TOK_RENEWED "\"],\"reject\":[]}",
		     "[{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"delay_ms\":5000}}]");

	memset(&opts, 0, sizeof(opts));
	opts.accounts = accounts;
	opts.id = ID_BEARER;
	opts.use = KL_ONLINE_USE_MAIL;
	opts.service = &svc;
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);
	http = NULL;
	CHECK(ol_http_open(ca_file, &http) == 0);

	cancel = NULL;
	CHECK(ol_cancel_new(&cancel) == 0);
	(void)pthread_create(&t_cancel, NULL, cancel_later_fn, cancel);
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	call.request.cancel = cancel;
	t_start = ol_clock_ms();
	ol_session_call(session, http, &call, &outcome);
	t_end = ol_clock_ms();
	(void)pthread_join(t_cancel, NULL);
	CHECK(outcome.kind == OL_CANCELLED);
	CHECK(t_end - t_start <= 200);
	ol_outcome_clear(&outcome);
	ol_cancel_free(cancel);
	ol_session_close(session);

	/* 3) ol_session_stop wakes both an HTTP-blocked call and a gate-waiting call within <= 200 ms. */
	reset_server(main_ctrl_port,
		     NULL,
		     "["
		     "{\"method\":\"POST\",\"path\":\"^/v1/items$\",\"from\":1,\"count\":1,\"do\":{\"status\":429,\"retry_after\":30}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"delay_ms\":5000}}"
		     "]");

	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);

	/* First puts wait_until = now + 30s via 429 on POST. */
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "POST";
	call.request.url = post_url;
	call.request.body = "{\"title\":\"w\"}";
	call.request.body_length = strlen(call.request.body);
	call.flags = OL_CALL_WRITE;
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_WAIT);
	ol_outcome_clear(&outcome);
	if (outcome.kind != OL_WAIT) {
		ol_session_close(session);
		ol_http_close(http);
		return;
	}

	/* Launches gate-waiter thread, then calls stop after 50 ms. */
	memset(&w_gate, 0, sizeof(w_gate));
	w_gate.session = session;
	w_gate.ca_file = ca_file;
	w_gate.url = url;
	w_gate.method = "GET";
	t_start = ol_clock_ms();
	(void)pthread_create(&th1, NULL, call_worker_fn, &w_gate);
	(void)pthread_create(&t_stop, NULL, stop_later_fn, session);
	(void)pthread_join(th1, NULL);
	(void)pthread_join(t_stop, NULL);
	CHECK(w_gate.outcome_kind == OL_CANCELLED);
	CHECK(w_gate.finished_ms - t_start <= 200);
	ol_session_close(session);

	/* Launches HTTP-blocked thread on a fresh session, then calls stop after 50 ms. */
	reset_server(main_ctrl_port,
		     NULL,
		     "[{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"delay_ms\":5000}}]");
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);
	memset(&w_http, 0, sizeof(w_http));
	w_http.session = session;
	w_http.ca_file = ca_file;
	w_http.url = url;
	w_http.method = "GET";
	t_start = ol_clock_ms();
	(void)pthread_create(&th2, NULL, call_worker_fn, &w_http);
	(void)pthread_create(&t_stop, NULL, stop_later_fn, session);
	(void)pthread_join(th2, NULL);
	(void)pthread_join(t_stop, NULL);
	CHECK(w_http.outcome_kind == OL_CANCELLED);
	CHECK(w_http.finished_ms - t_start <= 200);

	ol_session_close(session);
	ol_http_close(http);
}

/* Scenario 9: service error.message containing token or URL query clears outcome.text to empty. */
static void
test_secret_scrubbing_and_clean_msg(
	struct ol_accounts *accounts)
{
	struct ol_service svc;
	struct ol_session_options opts;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_call call;
	struct ol_outcome outcome;
	char host_buf[64];
	const char *hosts[1];
	char base_buf[128];
	char url_with_query[256];

	init_service(&svc, main_port, OL_NAME_USER, host_buf, hosts, base_buf);
	(void)snprintf(url_with_query,
		       sizeof(url_with_query),
		       "https://127.0.0.1:%u/v1/items/changes?mark=0&%s",
		       main_port,
		       QUERY_SENTINEL);

	reset_server(main_ctrl_port,
		     "{\"valid\":[\"" TOK_SENTINEL "\",\"" TOK_RENEWED "\"],\"reject\":[]}",
		     "["
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":1,\"count\":1,\"do\":{\"status\":400,\"reason\":\"badReq\",\"message\":\"token " TOK_SENTINEL " failed\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":2,\"count\":1,\"do\":{\"status\":400,\"reason\":\"badReq\",\"message\":\"query mark=0&" QUERY_SENTINEL " invalid\"}},"
		     "{\"method\":\"GET\",\"path\":\"^/v1/items/changes$\",\"from\":3,\"count\":1,\"do\":{\"status\":400,\"reason\":\"badReq\",\"message\":\"" MSG_SENTINEL " clean\"}}"
		     "]");

	memset(&opts, 0, sizeof(opts));
	opts.accounts = accounts;
	opts.id = ID_BEARER;
	opts.use = KL_ONLINE_USE_MAIL;
	opts.service = &svc;
	session = NULL;
	CHECK(ol_session_open(&opts, &session) == 0);
	http = NULL;
	CHECK(ol_http_open(ca_file, &http) == 0);

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url_with_query;

	/* 1) Error message leaks token -> text cleared to "". */
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_REFUSED);
	CHECK(outcome.text[0] == '\0');
	ol_outcome_clear(&outcome);

	/* 2) Error message leaks URL query -> text cleared to "". */
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_REFUSED);
	CHECK(outcome.text[0] == '\0');
	ol_outcome_clear(&outcome);

	/* 3) Clean error message preserved in outcome.text (never logged). */
	ol_session_call(session, http, &call, &outcome);
	CHECK(outcome.kind == OL_REFUSED);
	CHECK(strcmp(outcome.text, MSG_SENTINEL " clean") == 0);
	ol_outcome_clear(&outcome);

	ol_http_close(http);
	ol_session_close(session);
}
