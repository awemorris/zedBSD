/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * End-to-end host test suite for libonline control.[ch], daemon.[ch] and
 * tests/online-sample-daemon.c against accountd-fake and online-fake/sample.py.
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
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
#include <time.h>
#include <unistd.h>

#define ID_A		"11111111111111111111111111111111"
#define ID_B		"22222222222222222222222222222222"
#define ID_EX		"33333333333333333333333333333333"
#define ID_OK		"44444444444444444444444444444444"

#define SAMPLE_OP_CREATE	1U
#define SAMPLE_OP_PATCH		2U
#define SAMPLE_OP_DELETE	3U
#define SAMPLE_OP_UPLOAD	4U
#define SAMPLE_OP_APART		5U

#define SAMPLE_CTL_URGENT	256U
#define SAMPLE_CTL_COMMAND	257U

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

static int test_failures;
static const char *daemon_bin;
static const char *fake_acct_bin;
static const char *work_dir;
static unsigned main_port;
static unsigned main_ctrl_port;
static unsigned other_port;
static unsigned other_ctrl_port;
static unsigned closed_port;

static pthread_mutex_t watch_cb_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t watch_cb_cond = PTHREAD_COND_INITIALIZER;
static unsigned watch_cb_seq;

static void do_check(int cond, int line, const char *expr);
static int64_t mono_ms(void);
static void sleep_ms(int ms);
static void mkdir_p(const char *path);
static void on_watch_notify(void *context);
static int ctrl_http(unsigned port, const char *method, const char *path, const char *body, char **out_body);
static void reset_sample_server(unsigned ctrl_port, const char *plan_json, int require_auth);
static void add_sample_item(unsigned ctrl_port, const char *id, const char *title);
static int json_has_int(const char *json, const char *key, int64_t expected);
static int get_server_stats(unsigned ctrl_port, int64_t *created, int64_t *dups);
static void start_acct_fake(const char *sock_path, const char *acct_file, pid_t *pid_out);
static void stop_proc_sigterm(pid_t pid, int *exit_code_out, int64_t *elapsed_ms_out);
static int start_sample_daemon(const char *home, const char *acct_sock, pid_t *pid_out);
static int wait_watch_ready(struct ol_watch *w, int want_running, int timeout_ms);
static int wait_status_cond(struct ol_watch *w, const char *id, const char *phase, int paused, int timeout_ms);
static int send_sync_and_wait(struct ol_watch *w, unsigned op, const char *json, int timeout_ms, char **resp_out);
static int json_err_code(const char *json);
static int enqueue_local_change(const char *home, const char *acct_id, unsigned op, const char *object, const char *title, const char *base);
static int db_has_key(const char *home, const char *acct_id, const char *key, char **val_out);
static void write_file_str(const char *path, const char *text);
static int connect_raw_ctrl(const char *home);
static void encode_ctrl_hdr(unsigned char hdr[16], unsigned op, uint32_t len, uint32_t req);
static void test_lock_and_sigterm(void);
static void test_known_zero_and_idle_exit(void);
static void test_accountd_sync_hardening_and_urgent(void);
static void test_missing_adoption_and_returned(void);
static void test_pause_persistence_and_resume(void);
static void test_pause_and_resume_while_running(void);
static int64_t get_server_requests(unsigned ctrl_port);
static void test_extra_accounts_and_restart_order(void);
static void test_apart_offline_isolation(void);
static void test_damaged_newer_and_eio(void);
static void start_waiting_round(const char *name, char *home, size_t room, pid_t *acct_pid, pid_t *daemon_pid, struct ol_watch **watch_out);
static void test_command_while_waiting(void);
static void test_command_order(void);
static int serve_until_work(struct ol_control_server *server, struct ol_watch *watch, const char *json, size_t length, const struct ol_work *work, int timeout_ms);
static void test_work_status(void);

int
main(
	int argc,
	char **argv)
{
	if (argc != 9) {
		fprintf(stderr, "usage: %s DAEMON ACCT_FAKE WORK MAIN_PORT MAIN_CTRL OTHER_PORT OTHER_CTRL CLOSED_PORT\n", argv[0]);
		return 2;
	}

	daemon_bin = argv[1];
	fake_acct_bin = argv[2];
	work_dir = argv[3];
	main_port = (unsigned)atoi(argv[4]);
	main_ctrl_port = (unsigned)atoi(argv[5]);
	other_port = (unsigned)atoi(argv[6]);
	other_ctrl_port = (unsigned)atoi(argv[7]);
	closed_port = (unsigned)atoi(argv[8]);

	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	test_lock_and_sigterm();
	test_known_zero_and_idle_exit();
	test_accountd_sync_hardening_and_urgent();
	test_missing_adoption_and_returned();
	test_pause_persistence_and_resume();
	test_pause_and_resume_while_running();
	test_extra_accounts_and_restart_order();
	test_apart_offline_isolation();
	test_damaged_newer_and_eio();
	test_command_while_waiting();
	test_command_order();
	test_work_status();

	if (test_failures != 0) {
		printf("online-daemon: FAIL (%d)\n", test_failures);
		return 1;
	}

	printf("online-daemon: PASS\n");
	return 0;
}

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

static int64_t
mono_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void
sleep_ms(
	int ms)
{
	(void)poll(NULL, 0, ms);
}

static void
mkdir_p(
	const char *path)
{
	char tmp[512];
	char *p;

	(void)snprintf(tmp, sizeof(tmp), "%s", path);
	for (p = tmp + 1; *p != '\0'; p++) {
		if (*p == '/') {
			*p = '\0';
			(void)mkdir(tmp, 0700);
			*p = '/';
		}
	}
	(void)mkdir(tmp, 0700);
}

static void
on_watch_notify(
	void *context)
{
	(void)context;
	(void)pthread_mutex_lock(&watch_cb_lock);
	watch_cb_seq++;
	(void)pthread_cond_broadcast(&watch_cb_cond);
	(void)pthread_mutex_unlock(&watch_cb_lock);
}

static int
ctrl_http(
	unsigned port,
	const char *method,
	const char *path,
	const char *body,
	char **out_body)
{
	int fd;
	struct sockaddr_in sin;
	char req[4096];
	size_t body_len;
	size_t total;
	size_t sent;
	char *resp;
	size_t cap;
	size_t len;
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
	body_len = body != NULL ? strlen(body) : 0U;
	(void)snprintf(req, sizeof(req),
		       "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
		       method, path, body_len);
	total = strlen(req);
	sent = 0U;
	while (sent < total) {
		ssize_t w = write(fd, req + sent, total - sent);
		if (w <= 0)
			break;
		sent += (size_t)w;
	}
	if (body_len > 0U) {
		sent = 0U;
		while (sent < body_len) {
			ssize_t w = write(fd, body + sent, body_len - sent);
			if (w <= 0)
				break;
			sent += (size_t)w;
		}
	}

	cap = 4096U;
	len = 0U;
	resp = malloc(cap);
	if (resp != NULL) {
		for (;;) {
			ssize_t r;
			if (len + 1024U > cap) {
				char *grown = realloc(resp, cap * 2U);
				if (grown == NULL)
					break;
				resp = grown;
				cap *= 2U;
			}
			r = read(fd, resp + len, cap - len - 1U);
			if (r <= 0)
				break;
			len += (size_t)r;
		}
		resp[len] = '\0';
	}
	(void)close(fd);
	if (resp != NULL && out_body != NULL) {
		hdr_end = strstr(resp, "\r\n\r\n");
		if (hdr_end != NULL)
			*out_body = strdup(hdr_end + 4);
		else
			*out_body = strdup(resp);
	}
	free(resp);
	return 0;
}

static void
reset_sample_server(
	unsigned ctrl_port,
	const char *plan_json,
	int require_auth)
{
	char *out;
	const char *tok_json;

	out = NULL;
	(void)ctrl_http(ctrl_port, "POST", "/reset", "{}", &out);
	free(out);
	(void)ctrl_http(ctrl_port, "POST", "/plan", plan_json != NULL ? plan_json : "{\"rules\":[]}", &out);
	free(out);
	tok_json = require_auth != 0 ? "{\"require_auth\":true,\"reject\":[]}" : "{\"require_auth\":false,\"reject\":[]}";
	(void)ctrl_http(ctrl_port, "POST", "/tokens", tok_json, &out);
	free(out);
}

static void
add_sample_item(
	unsigned ctrl_port,
	const char *id,
	const char *title)
{
	char body[512];
	char *out;

	(void)snprintf(body, sizeof(body), "{\"op\":\"put\",\"id\":\"%s\",\"title\":\"%s\"}", id, title);
	out = NULL;
	(void)ctrl_http(ctrl_port, "POST", "/change", body, &out);
	free(out);
}

static int
json_has_int(
	const char *json,
	const char *key,
	int64_t expected)
{
	struct mj_value *root;
	int64_t val;
	int ok;

	if (json == NULL)
		return 0;
	root = NULL;
	if (ol_json_parse(json, strlen(json), &root) != 0)
		return 0;
	val = -999999;
	ok = (ol_json_integer(root, key, &val) == 0 && val == expected) ? 1 : 0;
	mj_free(root);
	return ok;
}

static int
get_server_stats(
	unsigned ctrl_port,
	int64_t *created,
	int64_t *dups)
{
	char *out;
	struct mj_value *root;
	int64_t c;
	int64_t d;

	out = NULL;
	if (ctrl_http(ctrl_port, "GET", "/stats", NULL, &out) != 0 || out == NULL)
		return -1;
	root = NULL;
	if (ol_json_parse(out, strlen(out), &root) != 0) {
		free(out);
		return -1;
	}
	c = 0;
	d = 0;
	(void)ol_json_integer(root, "created", &c);
	(void)ol_json_integer(root, "duplicate_creates", &d);
	if (created != NULL)
		*created = c;
	if (dups != NULL)
		*dups = d;
	mj_free(root);
	free(out);
	return 0;
}

static void
start_acct_fake(
	const char *sock_path,
	const char *acct_file,
	pid_t *pid_out)
{
	pid_t pid;
	int i;

	pid = fork();
	if (pid == 0) {
		execl(fake_acct_bin, fake_acct_bin, "-s", sock_path, "-f", acct_file, (char *)NULL);
		_exit(127);
	}
	*pid_out = pid;
	for (i = 0; i < 50; i++) {
		struct stat st;
		if (stat(sock_path, &st) == 0)
			break;
		sleep_ms(20);
	}
}

static void
stop_proc_sigterm(
	pid_t pid,
	int *exit_code_out,
	int64_t *elapsed_ms_out)
{
	int64_t t0;
	int st;
	pid_t r;

	if (pid <= 0)
		return;
	t0 = mono_ms();
	(void)kill(pid, SIGTERM);
	for (;;) {
		r = waitpid(pid, &st, WNOHANG);
		if (r == pid)
			break;
		if (mono_ms() - t0 >= 4000) {
			(void)kill(pid, SIGKILL);
			(void)waitpid(pid, &st, 0);
			break;
		}
		sleep_ms(10);
	}
	if (elapsed_ms_out != NULL)
		*elapsed_ms_out = mono_ms() - t0;
	if (exit_code_out != NULL) {
		if (WIFEXITED(st))
			*exit_code_out = WEXITSTATUS(st);
		else
			*exit_code_out = -1;
	}
}

static int
start_sample_daemon(
	const char *home,
	const char *acct_sock,
	pid_t *pid_out)
{
	pid_t pid;

	pid = fork();
	if (pid == 0) {
		(void)setenv("HOME", home, 1);
		if (acct_sock != NULL)
			(void)setenv("KL_ACCOUNTD_SOCKET", acct_sock, 1);
		else
			(void)unsetenv("KL_ACCOUNTD_SOCKET");
		(void)unsetenv("WAYLAND_DISPLAY");
		(void)unsetenv("WAYLAND_SOCKET");
		execl(daemon_bin, daemon_bin, (char *)NULL);
		_exit(127);
	}
	if (pid < 0)
		return -1;
	if (pid_out != NULL)
		*pid_out = pid;
	return 0;
}

static int
wait_watch_ready(
	struct ol_watch *w,
	int want_running,
	int timeout_ms)
{
	int64_t deadline;
	struct ol_status st;

	deadline = mono_ms() + timeout_ms;
	for (;;) {
		(void)ol_watch_get(w, 0U, &st);
		if (st.running == want_running)
			return 1;
		if (mono_ms() >= deadline)
			return 0;
		sleep_ms(20);
	}
}

static int
wait_status_cond(
	struct ol_watch *w,
	const char *id,
	const char *phase,
	int paused,
	int timeout_ms)
{
	int64_t deadline;
	struct ol_status st;
	size_t i;

	deadline = mono_ms() + timeout_ms;
	for (;;) {
		(void)ol_watch_get(w, 0U, &st);
		if (st.running != 0) {
			for (i = 0U; i < st.count; i++) {
				if (strcmp(st.accounts[i].id, id) != 0)
					continue;
				if ((phase == NULL || strcmp(st.accounts[i].phase, phase) == 0) &&
				    (paused < 0 || st.accounts[i].paused == paused)) {
					return 1;
				}
			}
		}
		if (mono_ms() >= deadline)
			return 0;
		sleep_ms(25);
	}
}

static int
send_sync_and_wait(
	struct ol_watch *w,
	unsigned op,
	const char *json,
	int timeout_ms,
	char **resp_out)
{
	uint32_t req_id;
	int64_t deadline;

	req_id = 0U;
	if (ol_watch_send(w, 0U, op, json, &req_id) != 0)
		return -1;
	deadline = mono_ms() + timeout_ms;
	for (;;) {
		size_t k;
		uint32_t rid;
		char *ans;

		while (ol_watch_answer(w, &k, &rid, &ans) != 0) {
			if (rid == req_id) {
				if (resp_out != NULL)
					*resp_out = ans;
				else
					free(ans);
				return 0;
			}
			free(ans);
		}
		if (mono_ms() >= deadline)
			return -1;
		sleep_ms(15);
	}
}

static int
json_err_code(
	const char *json)
{
	struct mj_value *root;
	int64_t err;

	if (json == NULL)
		return -1;
	root = NULL;
	if (ol_json_parse(json, strlen(json), &root) != 0)
		return -1;
	err = -1;
	(void)ol_json_integer(root, "error", &err);
	mj_free(root);
	return (int)err;
}

static int
enqueue_local_change(
	const char *home,
	const char *acct_id,
	unsigned op,
	const char *object,
	const char *title,
	const char *base)
{
	char dir[512];
	struct ol_change ch;
	struct mj_value *patch;
	char uuid[37];
	int rc;

	(void)snprintf(dir, sizeof(dir), "%s/.local/share/keiland/sample/%s", home, acct_id);
	memset(&ch, 0, sizeof(ch));
	ch.op = op;
	ch.object = (char *)object;
	ch.base = (char *)base;
	patch = mj_new(MJ_OBJECT);
	if (patch == NULL)
		return -1;
	if (title != NULL)
		(void)ol_json_set_text(patch, "title", title);
	ch.patch = patch;
	rc = ol_incoming_put(dir, &ch, -1, uuid);
	mj_free(patch);
	return rc;
}

static int
db_has_key(
	const char *home,
	const char *acct_id,
	const char *key,
	char **val_out)
{
	char db_path[512];
	struct ol_db *db;
	void *val;
	size_t len;
	int err;

	if (val_out != NULL)
		*val_out = NULL;
	(void)snprintf(db_path, sizeof(db_path), "%s/.local/share/keiland/sample/%s/data.db", home, acct_id);
	db = NULL;
	if (ol_db_open(db_path, 0U, &db, NULL) != 0)
		return 0;
	val = NULL;
	len = 0U;
	err = ol_db_get(db, key, &val, &len);
	ol_db_close(db);
	if (err == 0) {
		if (val_out != NULL)
			*val_out = (char *)val;
		else
			free(val);
		return 1;
	}
	return 0;
}

static void
write_file_str(
	const char *path,
	const char *text)
{
	FILE *f;

	f = fopen(path, "w");
	if (f != NULL) {
		(void)fputs(text, f);
		(void)fclose(f);
	}
}

static int
connect_raw_ctrl(
	const char *home)
{
	struct sockaddr_un addr;
	char sock_path[1024];
	size_t plen;
	int fd;

	(void)snprintf(sock_path, sizeof(sock_path), "%s/.local/share/keiland/sample/control.sock", home);
	plen = strlen(sock_path);
	if (plen >= sizeof(addr.sun_path))
		return -1;
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path, sock_path, plen + 1U);
	if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
		(void)close(fd);
		return -1;
	}
	return fd;
}

static void
encode_ctrl_hdr(
	unsigned char hdr[16],
	unsigned op,
	uint32_t len,
	uint32_t req)
{
	hdr[0] = 0x4fU;
	hdr[1] = 0x4cU;
	hdr[2] = 0x43U;
	hdr[3] = 0x31U;
	hdr[4] = 1U;
	hdr[5] = 0U;
	hdr[6] = (unsigned char)(op & 0xffU);
	hdr[7] = (unsigned char)((op >> 8U) & 0xffU);
	hdr[8] = (unsigned char)(len & 0xffU);
	hdr[9] = (unsigned char)((len >> 8U) & 0xffU);
	hdr[10] = (unsigned char)((len >> 16U) & 0xffU);
	hdr[11] = (unsigned char)((len >> 24U) & 0xffU);
	hdr[12] = (unsigned char)(req & 0xffU);
	hdr[13] = (unsigned char)((req >> 8U) & 0xffU);
	hdr[14] = (unsigned char)((req >> 16U) & 0xffU);
	hdr[15] = (unsigned char)((req >> 24U) & 0xffU);
}

static void
test_lock_and_sigterm(void)
{
	char home[256];
	char conf[512];
	char acct_sock[512];
	char acct_file[512];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	pid_t d2;
	int st2;
	int code1;
	int64_t elapsed;
	struct ol_watch *w;
	char *ans;

	printf("== test_lock_and_sigterm\n");
	(void)snprintf(home, sizeof(home), "%s/1", work_dir);
	(void)snprintf(conf, sizeof(conf), "%s/.config/keiland", home);
	mkdir_p(conf);
	(void)snprintf(conf, sizeof(conf), "%s/.config/keiland/sample.conf", home);
	write_file_str(conf, "background=1\n");

	(void)snprintf(acct_sock, sizeof(acct_sock), "%s/acct.sock", home);
	(void)snprintf(acct_file, sizeof(acct_file), "%s/accts.txt", home);
	write_file_str(acct_file, "");
	start_acct_fake(acct_sock, acct_file, &acct_pid);

	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	(void)setenv("HOME", home, 1);
	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_watch_ready(w, 1, 5000) == 1);

	/* Second daemon instance must exit immediately with 75 (lock held). */
	CHECK(start_sample_daemon(home, acct_sock, &d2) == 0);
	(void)waitpid(d2, &st2, 0);
	CHECK(WIFEXITED(st2) && WEXITSTATUS(st2) == 75);

	/* SIGTERM must stop first daemon cleanly with 76 within 3 seconds. */
	stop_proc_sigterm(d1, &code1, &elapsed);
	CHECK(code1 == 76);
	CHECK(elapsed <= 3000);

	/* ol_watch drops to running == 0 and times out pending send with ENOTCONN. */
	CHECK(wait_watch_ready(w, 0, 5000) == 1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_STATUS, "{}", 7000, &ans) == 0);
	CHECK(json_err_code(ans) == ENOTCONN);
	free(ans);

	ol_watch_close(w);
	stop_proc_sigterm(acct_pid, NULL, NULL);
}

static void
test_known_zero_and_idle_exit(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	pid_t acct_pid;
	pid_t d1;
	int st;
	int64_t deadline;
	int exited;

	printf("== test_known_zero_and_idle_exit\n");
	(void)snprintf(home, sizeof(home), "%s/2", work_dir);
	mkdir_p(home);
	(void)snprintf(acct_sock, sizeof(acct_sock), "%s/acct.sock", home);
	(void)snprintf(acct_file, sizeof(acct_file), "%s/accts.txt", home);

	/* Without accountd (known == 0), daemon must NOT exit 0. */
	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	sleep_ms(1200);
	CHECK(waitpid(d1, &st, WNOHANG) == 0);

	/* Starting empty accountd transitions known == 1 -> clean exit(0) after 60s scaled (~500 ms). */
	write_file_str(acct_file, "");
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	exited = 0;
	deadline = mono_ms() + 4000;
	while (mono_ms() < deadline) {
		if (waitpid(d1, &st, WNOHANG) == d1) {
			exited = 1;
			break;
		}
		sleep_ms(20);
	}
	CHECK(exited == 1);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
	stop_proc_sigterm(acct_pid, NULL, NULL);
}

static void
test_accountd_sync_hardening_and_urgent(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	char items_json[256];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	int raw_fd;
	int slow_fd;
	unsigned char bad_hdr[16];
	struct ol_status st;
	char chg_acct[33];
	int got_store;
	int64_t t0;
	unsigned i;

	printf("== test_accountd_sync_hardening_and_urgent\n");
	(void)snprintf(home, sizeof(home), "%s/3", work_dir);
	mkdir_p(home);
	(void)snprintf(acct_sock, sizeof(acct_sock), "%s/acct.sock", home);
	(void)snprintf(acct_file, sizeof(acct_file), "%s/accts.txt", home);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");

	(void)items_json;
	reset_sample_server(main_ctrl_port, NULL, 1);
	add_sample_item(main_ctrl_port, "seed-1", "SEED_SECRET_TITLE");

	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	(void)setenv("HOME", home, 1);

	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_watch_ready(w, 1, 5000) == 1);
	CHECK(wait_status_cond(w, ID_A, "idle", 0, 5000) == 1);
	CHECK(db_has_key(home, ID_A, "i/items/seed-1", NULL) == 1);

	/* Triggers a new item while WATCH is subscribed and verifies store-changed arrives. */
	while (ol_watch_store_changed(w, 0U, chg_acct) != 0)
		;
	add_sample_item(main_ctrl_port, "seed-2", "SEED_TWO");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	got_store = 0;
	for (i = 0U; i < 60U; i++) {
		if (ol_watch_store_changed(w, 0U, chg_acct) != 0) {
			got_store = (strcmp(chg_acct, ID_A) == 0);
			break;
		}
		sleep_ms(25);
	}
	CHECK(got_store == 1);

	/* Verifies leave ops 13..18 validate missing account parameter with EINVAL. */
	for (i = OL_OP_UNSENT; i <= OL_OP_RELEASE; i++) {
		ans = NULL;
		CHECK(send_sync_and_wait(w, i, "{}", 2000, &ans) == 0);
		CHECK(json_err_code(ans) == EINVAL);
		free(ans);
	}

	/* Verifies FRONT lease and urgent responsiveness during slow round. */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FRONT, "{}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	reset_sample_server(main_ctrl_port,
			    "{\"rules\":[{\"when\":{\"method\":\"GET\",\"path\":\"/v1/items/changes\"},\"do\":{\"delay_ms\":800}}]}",
			    1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	sleep_ms(50);

	t0 = mono_ms();
	ans = NULL;
	CHECK(send_sync_and_wait(w, SAMPLE_CTL_URGENT, "{}", 2000, &ans) == 0);
	CHECK(mono_ms() - t0 < 400);
	CHECK(json_has_int(ans, "urgent", 1) == 1);
	free(ans);
	reset_sample_server(main_ctrl_port, NULL, 1);

	/* Malformed magic, version and oversize frames must close the offending socket without hurting watcher. */
	raw_fd = connect_raw_ctrl(home);
	CHECK(raw_fd >= 0);
	if (raw_fd >= 0) {
		char junk[4];
		encode_ctrl_hdr(bad_hdr, OL_OP_STATUS, 2U, 1U);
		bad_hdr[0] = 0x00U;
		(void)write(raw_fd, bad_hdr, 16U);
		CHECK(read(raw_fd, junk, sizeof(junk)) <= 0);
		(void)close(raw_fd);
	}
	raw_fd = connect_raw_ctrl(home);
	CHECK(raw_fd >= 0);
	if (raw_fd >= 0) {
		char junk[4];
		encode_ctrl_hdr(bad_hdr, OL_OP_STATUS, 2U, 1U);
		bad_hdr[4] = 9U;
		(void)write(raw_fd, bad_hdr, 16U);
		CHECK(read(raw_fd, junk, sizeof(junk)) <= 0);
		(void)close(raw_fd);
	}
	raw_fd = connect_raw_ctrl(home);
	CHECK(raw_fd >= 0);
	if (raw_fd >= 0) {
		char junk[4];
		encode_ctrl_hdr(bad_hdr, OL_OP_STATUS, 70000U, 1U);
		(void)write(raw_fd, bad_hdr, 16U);
		CHECK(read(raw_fd, junk, sizeof(junk)) <= 0);
		(void)close(raw_fd);
	}

	/* Slow unreading client exceeding 256 KiB output buffer is dropped without stalling ol_watch. */
	slow_fd = connect_raw_ctrl(home);
	CHECK(slow_fd >= 0);
	if (slow_fd >= 0) {
		for (i = 0U; i < 1200U; i++) {
			encode_ctrl_hdr(bad_hdr, OL_OP_STATUS, 2U, i + 1U);
			if (write(slow_fd, bad_hdr, 16U) != 16 || write(slow_fd, "{}", 2U) != 2)
				break;
		}
		ans = NULL;
		CHECK(send_sync_and_wait(w, OL_OP_STATUS, "{}", 2000, &ans) == 0);
		CHECK(ol_status_from_json(ans, strlen(ans), &st) == 0 && st.count == 1U);
		free(ans);
		(void)close(slow_fd);
	}

	/* Restarting accountd keeps daemon healthy. */
	stop_proc_sigterm(acct_pid, NULL, NULL);
	sleep_ms(100);
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	ol_watch_close(w);
	stop_proc_sigterm(d1, NULL, NULL);
	stop_proc_sigterm(acct_pid, NULL, NULL);
}

static void
test_missing_adoption_and_returned(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	int64_t base_created;
	int64_t created;
	int64_t dups;
	char dir_a[512];
	char dir_b[512];
	struct stat st;

	printf("== test_missing_adoption_and_returned\n");
	(void)snprintf(home, sizeof(home), "%s/4", work_dir);
	mkdir_p(home);
	(void)snprintf(acct_sock, sizeof(acct_sock), "%s/acct.sock", home);
	(void)snprintf(acct_file, sizeof(acct_file), "%s/accts.txt", home);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");

	reset_sample_server(main_ctrl_port, NULL, 1);
	base_created = 0;
	(void)get_server_stats(main_ctrl_port, &base_created, &dups);
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	(void)setenv("HOME", home, 1);

	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 0, 5000) == 1);

	/* Empty account list -> wait past 60s scaled -> missing (nothing erased). */
	write_file_str(acct_file, "");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_status_cond(w, ID_A, "missing", -1, 5000) == 1);
	(void)snprintf(dir_a, sizeof(dir_a), "%s/.local/share/keiland/sample/%s/data.db", home, ID_A);
	CHECK(stat(dir_a, &st) == 0);

	/* Queue a local change while missing, then restore account with DIFFERENT ID B and same address. */
	CHECK(enqueue_local_change(home, ID_A, SAMPLE_OP_CREATE, "new-u1", "created-via-adopt", NULL) == 0);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	free(ans);
	sleep_ms(100);

	created = -1;
	(void)get_server_stats(main_ctrl_port, &created, &dups);
	CHECK(created == base_created);

	write_file_str(acct_file, ID_B "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_status_cond(w, ID_B, "idle", 0, 5000) == 1);
	(void)snprintf(dir_b, sizeof(dir_b), "%s/.local/share/keiland/sample/%s/data.db", home, ID_B);
	CHECK(stat(dir_b, &st) == 0);

	/* Change must stay blocked with "returned" and NOT be sent automatically. */
	sleep_ms(200);
	created = -1;
	(void)get_server_stats(main_ctrl_port, &created, &dups);
	CHECK(created == base_created);

	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_BLOCKED, "{\"account\":\"" ID_B "\"}", 2000, &ans) == 0);
	CHECK(ans != NULL && strstr(ans, "\"returned\"") != NULL);
	free(ans);

	/* RETRY without seq must NOT retry "returned"; RETRY with seq delivers once. */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RETRY, "{\"account\":\"" ID_B "\"}", 2000, &ans) == 0);
	free(ans);
	sleep_ms(150);
	(void)get_server_stats(main_ctrl_port, &created, &dups);
	CHECK(created == base_created);

	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_BLOCKED, "{\"account\":\"" ID_B "\"}", 2000, &ans) == 0);
	{
		struct mj_value *root = NULL;
		struct mj_value *arr;
		int64_t seq = 0;

		if (ans != NULL && ol_json_parse(ans, strlen(ans), &root) == 0) {
			arr = ol_json_array(root, "changes");
			if (arr != NULL && arr->child != NULL)
				(void)ol_json_integer(arr->child, "seq", &seq);
			mj_free(root);
		}
		free(ans);
		CHECK(seq > 0);
		if (seq > 0) {
			char rjson[128];
			(void)snprintf(rjson, sizeof(rjson), "{\"account\":\"%s\",\"seq\":%lld}", ID_B, (long long)seq);
			ans = NULL;
			CHECK(send_sync_and_wait(w, OL_OP_RETRY, rjson, 2000, &ans) == 0);
			CHECK(json_err_code(ans) == 0);
			free(ans);
		}
	}

	{
		int64_t dl = mono_ms() + 4000;
		while (mono_ms() < dl) {
			(void)get_server_stats(main_ctrl_port, &created, &dups);
			if (created == base_created + 1)
				break;
			sleep_ms(30);
		}
	}
	CHECK(created == base_created + 1 && dups == 0);

	ol_watch_close(w);
	stop_proc_sigterm(d1, NULL, NULL);
	stop_proc_sigterm(acct_pid, NULL, NULL);
}

static void
test_pause_persistence_and_resume(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	int64_t base_created;
	int64_t created;
	int64_t dups;
	int64_t dl;

	printf("== test_pause_persistence_and_resume\n");
	(void)snprintf(home, sizeof(home), "%s/5", work_dir);
	mkdir_p(home);
	(void)snprintf(acct_sock, sizeof(acct_sock), "%s/acct.sock", home);
	(void)snprintf(acct_file, sizeof(acct_file), "%s/accts.txt", home);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");

	reset_sample_server(main_ctrl_port, NULL, 1);
	base_created = 0;
	(void)get_server_stats(main_ctrl_port, &base_created, &dups);
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	(void)setenv("HOME", home, 1);

	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 0, 5000) == 1);

	/* PAUSE {} -> SYNC returns EPERM, command (op 257) still runs, TAKE queues without sending. */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_PAUSE, "{}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	CHECK(wait_status_cond(w, ID_A, "paused", 1, 3000) == 1);

	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == EPERM);
	free(ans);

	ans = NULL;
	CHECK(send_sync_and_wait(w, SAMPLE_CTL_COMMAND, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	CHECK(json_has_int(ans, "command", 1) == 1 && json_has_int(ans, "paused", 1) == 1);
	free(ans);

	CHECK(enqueue_local_change(home, ID_A, SAMPLE_OP_CREATE, "new-p1", "paused-1", NULL) == 0);
	CHECK(enqueue_local_change(home, ID_A, SAMPLE_OP_CREATE, "new-p2", "paused-2", NULL) == 0);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	free(ans);
	sleep_ms(150);
	created = -1;
	(void)get_server_stats(main_ctrl_port, &created, &dups);
	CHECK(created == base_created);

	/* Restart daemon -> pause persists across restart. */
	stop_proc_sigterm(d1, NULL, NULL);
	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "paused", 1, 5000) == 1);
	sleep_ms(150);
	(void)get_server_stats(main_ctrl_port, &created, &dups);
	CHECK(created == base_created);

	/* RESUME {} -> both queued changes delivered once each. */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RESUME, "{}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	dl = mono_ms() + 5000;
	while (mono_ms() < dl) {
		(void)get_server_stats(main_ctrl_port, &created, &dups);
		if (created == base_created + 2)
			break;
		sleep_ms(30);
	}
	CHECK(created == base_created + 2 && dups == 0);

	ol_watch_close(w);
	stop_proc_sigterm(d1, NULL, NULL);
	stop_proc_sigterm(acct_pid, NULL, NULL);
}

/* Returns how many requests the service has had since its last reset, or -1. */
static int64_t
get_server_requests(
	unsigned ctrl_port)
{
	char *out;
	struct mj_value *root;
	int64_t total;
	int error;

	out = NULL;
	error = ctrl_http(ctrl_port, "GET", "/stats", NULL, &out);
	if (error != 0 || out == NULL)
		return -1;
	root = NULL;
	error = ol_json_parse(out, strlen(out), &root);
	free(out);
	if (error != 0)
		return -1;
	total = -1;
	(void)ol_json_integer(root, "total_requests", &total);
	mj_free(root);

	/* Succeeded: the count is read. */
	return total;
}

/*
 * A pause and a resume of a daemon that keeps running: no request goes out
 * while it is paused, a call in progress is cut, and the calls after the
 * resume reach the service again.
 */
static void
test_pause_and_resume_while_running(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	int64_t base_created;
	int64_t created;
	int64_t dups;
	int64_t before;
	int64_t after;
	int64_t deadline;
	uint32_t request;
	int found;
	int i;

	printf("== test_pause_and_resume_while_running\n");
	(void)snprintf(home, sizeof(home), "%s/9", work_dir);
	mkdir_p(home);
	(void)snprintf(acct_sock, sizeof(acct_sock), "%s/acct.sock", home);
	(void)snprintf(acct_file, sizeof(acct_file), "%s/accts.txt", home);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");

	reset_sample_server(main_ctrl_port, NULL, 1);
	base_created = 0;
	dups = 0;
	(void)get_server_stats(main_ctrl_port, &base_created, &dups);
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	(void)setenv("HOME", home, 1);

	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 0, 5000) == 1);

	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_PAUSE, "{}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	CHECK(wait_status_cond(w, ID_A, "paused", 1, 3000) == 1);
	sleep_ms(200);

	/* A change on each side while paused makes no request. */
	before = get_server_requests(main_ctrl_port);
	add_sample_item(main_ctrl_port, "live-1", "live one");
	CHECK(enqueue_local_change(home, ID_A, SAMPLE_OP_CREATE, "new-l1", "live-local-1", NULL) == 0);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	free(ans);
	sleep_ms(400);
	after = get_server_requests(main_ctrl_port);
	CHECK(before >= 0 && after == before);

	/* Resumed, the same process fetches and sends. */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RESUME, "{}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	found = 0;
	created = -1;
	deadline = mono_ms() + 5000;
	while (mono_ms() < deadline) {
		found = db_has_key(home, ID_A, "i/items/live-1", NULL);
		(void)get_server_stats(main_ctrl_port, &created, &dups);
		if (found == 1 && created == base_created + 1)
			break;
		sleep_ms(30);
	}
	CHECK(found == 1);
	CHECK(created == base_created + 1 && dups == 0);

	/*
	 * A pause cuts the call in progress: the service holds its answer for
	 * five seconds, and the fetch after the resume is done well before.
	 */
	reset_sample_server(main_ctrl_port,
		"{\"rules\":[{\"method\":\"GET\",\"path\":\"/v1/items/changes\",\"count\":1,\"do\":{\"delay_ms\":5000}}]}",
		1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	sleep_ms(300);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_PAUSE, "{}", 2000, &ans) == 0);
	free(ans);
	sleep_ms(300);
	add_sample_item(main_ctrl_port, "live-2", "live two");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RESUME, "{}", 2000, &ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	found = 0;
	deadline = mono_ms() + 3000;
	while (mono_ms() < deadline) {
		found = db_has_key(home, ID_A, "i/items/live-2", NULL);
		if (found == 1)
			break;
		sleep_ms(30);
	}
	CHECK(found == 1);

	/* Pause and resume at once, over and over, while calls are running. */
	reset_sample_server(main_ctrl_port,
		"{\"rules\":[{\"method\":\"GET\",\"path\":\"/v1/items/changes\",\"count\":null,\"do\":{\"delay_ms\":100}}]}",
		1);
	for (i = 0; i < 40; i++) {
		request = 0U;
		CHECK(ol_watch_send(w, 0U, OL_OP_SYNC, "{}", &request) == 0);
		sleep_ms((i % 8) * 20);
		ans = NULL;
		CHECK(send_sync_and_wait(w, OL_OP_PAUSE, "{}", 2000, &ans) == 0);
		free(ans);
		ans = NULL;
		CHECK(send_sync_and_wait(w, OL_OP_RESUME, "{}", 2000, &ans) == 0);
		free(ans);
	}
	reset_sample_server(main_ctrl_port, NULL, 1);
	add_sample_item(main_ctrl_port, "live-3", "live three");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	found = 0;
	deadline = mono_ms() + 5000;
	while (mono_ms() < deadline) {
		found = db_has_key(home, ID_A, "i/items/live-3", NULL);
		if (found == 1)
			break;
		sleep_ms(30);
	}
	CHECK(found == 1);

	ol_watch_close(w);
	stop_proc_sigterm(d1, NULL, NULL);
	stop_proc_sigterm(acct_pid, NULL, NULL);
}

static void
test_extra_accounts_and_restart_order(void)
{
	char home[256];
	char conf_dir[512];
	char extra_path[1024];
	char extra_buf[512];
	const char *kinds[1] = { "sample" };
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	struct mj_value *uobj;
	int64_t b1;
	int64_t b2;
	int64_t e2;
	int64_t lbegin;
	int64_t lend;

	printf("== test_extra_accounts_and_restart_order\n");
	(void)snprintf(home, sizeof(home), "%s/6", work_dir);
	(void)snprintf(conf_dir, sizeof(conf_dir), "%s/.config/keiland", home);
	mkdir_p(conf_dir);
	(void)snprintf(extra_path, sizeof(extra_path), "%s/sample-extra.json", conf_dir);

	reset_sample_server(main_ctrl_port, NULL, 0);
	add_sample_item(main_ctrl_port, "ex-main", "m1");
	reset_sample_server(other_ctrl_port, NULL, 0);
	add_sample_item(other_ctrl_port, "ex-other", "o1");

	(void)snprintf(extra_buf, sizeof(extra_buf),
		       "{\"accounts\":[{\"id\":\"%s\",\"service\":1,\"address\":\"ex@example.com\",\"port\":%u}]}",
		       ID_EX, main_port);
	write_file_str(extra_path, extra_buf);

	/* Start daemon WITHOUT accountd socket at all. */
	CHECK(start_sample_daemon(home, NULL, &d1) == 0);
	(void)setenv("HOME", home, 1);

	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_EX, "idle", 0, 5000) == 1);
	CHECK(db_has_key(home, ID_EX, "i/items/ex-main", NULL) == 1);

	/* Unreadable extra keeps existing extra account intact. */
	write_file_str(extra_path, "{bad json");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	CHECK(wait_status_cond(w, ID_EX, NULL, 0, 2000) == 1);

	/* Identical extra content must NOT restart worker. */
	write_file_str(extra_path, extra_buf);
	ans = NULL;
	CHECK(send_sync_and_wait(w, SAMPLE_CTL_URGENT, "{}", 2000, &ans) == 0);
	uobj = NULL;
	b1 = 0;
	if (ans != NULL && ol_json_parse(ans, strlen(ans), &uobj) == 0) {
		(void)ol_json_integer(uobj, "begin_count", &b1);
		mj_free(uobj);
	}
	free(ans);

	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);

	ans = NULL;
	CHECK(send_sync_and_wait(w, SAMPLE_CTL_URGENT, "{}", 2000, &ans) == 0);
	uobj = NULL;
	b2 = 0;
	if (ans != NULL && ol_json_parse(ans, strlen(ans), &uobj) == 0) {
		(void)ol_json_integer(uobj, "begin_count", &b2);
		mj_free(uobj);
	}
	free(ans);
	CHECK(b1 == b2);

	/* Changing extra port restarts worker with end finishing strictly before new begin. */
	(void)snprintf(extra_buf, sizeof(extra_buf),
		       "{\"accounts\":[{\"id\":\"%s\",\"service\":1,\"address\":\"ex@example.com\",\"port\":%u}]}",
		       ID_EX, other_port);
	write_file_str(extra_path, extra_buf);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 3000, &ans) == 0);
	free(ans);
	sleep_ms(300);

	ans = NULL;
	CHECK(send_sync_and_wait(w, SAMPLE_CTL_URGENT, "{}", 2000, &ans) == 0);
	uobj = NULL;
	b2 = 0;
	e2 = 0;
	lbegin = 0;
	lend = 0;
	if (ans != NULL && ol_json_parse(ans, strlen(ans), &uobj) == 0) {
		(void)ol_json_integer(uobj, "begin_count", &b2);
		(void)ol_json_integer(uobj, "end_count", &e2);
		(void)ol_json_integer(uobj, "last_begin_seq", &lbegin);
		(void)ol_json_integer(uobj, "last_end_seq", &lend);
		mj_free(uobj);
	}
	free(ans);
	CHECK(b2 == b1 + 1);
	CHECK(e2 >= 1);
	CHECK(lend > 0 && lbegin > lend);
	CHECK(db_has_key(home, ID_EX, "i/items/ex-other", NULL) == 1);

	ol_watch_close(w);
	stop_proc_sigterm(d1, NULL, NULL);
}

static void
test_apart_offline_isolation(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	struct ol_status st;
	char *ans;
	char *out;
	int64_t dl;
	int saw_offline_err;

	printf("== test_apart_offline_isolation\n");
	(void)snprintf(home, sizeof(home), "%s/7", work_dir);
	mkdir_p(home);
	(void)snprintf(acct_sock, sizeof(acct_sock), "%s/acct.sock", home);
	(void)snprintf(acct_file, sizeof(acct_file), "%s/accts.txt", home);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");

	reset_sample_server(main_ctrl_port, NULL, 1);
	add_sample_item(main_ctrl_port, "ap-1", "a1");
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	(void)setenv("HOME", home, 1);

	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 0, 5000) == 1);

	/* Enqueue SAMPLE_OP_APART targeting closed_port -> apart=1 OFFLINE. */
	CHECK(enqueue_local_change(home, ID_A, SAMPLE_OP_APART, "i/items/ap-1", "apart-title", "1") == 0);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	free(ans);

	saw_offline_err = 0;
	dl = mono_ms() + 4000;
	while (mono_ms() < dl) {
		(void)ol_watch_get(w, 0U, &st);
		if (st.count == 1U &&
		    strcmp(st.accounts[0].phase, "idle") == 0 &&
		    strcmp(st.accounts[0].error, "offline") == 0) {
			saw_offline_err = 1;
			break;
		}
		sleep_ms(30);
	}
	CHECK(saw_offline_err == 1);

	/* Round must continue fetching new items while OP_APART is apart-blocked. */
	out = NULL;
	(void)ctrl_http(main_ctrl_port, "POST", "/change", "{\"op\":\"put\",\"id\":\"ap-2\",\"title\":\"new-during-apart\"}", &out);
	free(out);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	dl = mono_ms() + 3000;
	while (mono_ms() < dl) {
		if (db_has_key(home, ID_A, "i/items/ap-2", NULL) != 0)
			break;
		sleep_ms(30);
	}
	CHECK(db_has_key(home, ID_A, "i/items/ap-2", NULL) == 1);

	ol_watch_close(w);
	stop_proc_sigterm(d1, NULL, NULL);
	stop_proc_sigterm(acct_pid, NULL, NULL);
}

static void
test_damaged_newer_and_eio(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	char db_path[512];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	char *seen_val;
	int fd;
	unsigned char saved_hdr[32];
	unsigned char bad_hdr[32];
	struct stat st1;
	struct stat st2;
	int64_t base_created;
	int64_t created;
	int64_t dups;
	int64_t dl;

	printf("== test_damaged_newer_and_eio\n");
	(void)snprintf(home, sizeof(home), "%s/8", work_dir);
	mkdir_p(home);
	(void)snprintf(acct_sock, sizeof(acct_sock), "%s/acct.sock", home);
	(void)snprintf(acct_file, sizeof(acct_file), "%s/accts.txt", home);
	write_file_str(acct_file,
		       ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"
		       ID_OK "\t1\t1\t0\tbob@example.com\tbob\tTOK_SECRET_2\t3600\n");

	reset_sample_server(main_ctrl_port, NULL, 1);
	add_sample_item(main_ctrl_port, "d1", "one");
	base_created = 0;
	(void)get_server_stats(main_ctrl_port, &base_created, &dups);
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	(void)setenv("HOME", home, 1);

	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 0, 5000) == 1);
	CHECK(wait_status_cond(w, ID_OK, "idle", 0, 5000) == 1);

	/* First open had no n/last, so n/begin -> begin saw ol_worker_damaged() == 1. */
	seen_val = NULL;
	CHECK(db_has_key(home, ID_A, "k/damaged_seen", &seen_val) == 1);
	free(seen_val);

	/* Mid-run EIO: append 1 byte to ID_A data.db while running, then trigger TAKE -> end -> reopen -> begin -> deliver once. */
	(void)snprintf(db_path, sizeof(db_path), "%s/.local/share/keiland/sample/%s/data.db", home, ID_A);
	fd = open(db_path, O_WRONLY | O_APPEND);
	CHECK(fd >= 0);
	if (fd >= 0) {
		unsigned char junk_byte = 0xffU;
		CHECK(write(fd, &junk_byte, 1U) == 1);
		(void)close(fd);
	}
	CHECK(enqueue_local_change(home, ID_A, SAMPLE_OP_CREATE, "new-eio", "after-eio", NULL) == 0);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	free(ans);
	dl = mono_ms() + 4000;
	while (mono_ms() < dl) {
		(void)get_server_stats(main_ctrl_port, &created, &dups);
		if (created == base_created + 1)
			break;
		sleep_ms(30);
	}
	CHECK(created == base_created + 1 && dups == 0);

	/* Stop daemon, delete data.db, restart -> n/last missing -> ol_worker_damaged() == 1 again. */
	stop_proc_sigterm(d1, NULL, NULL);
	CHECK(unlink(db_path) == 0);
	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 0, 5000) == 1);
	seen_val = NULL;
	CHECK(db_has_key(home, ID_A, "k/damaged_seen", &seen_val) == 1);
	free(seen_val);

	/* Stop daemon, stamp OLDB0002 header on ID_A, queue incoming change, verify broken/newer & untouched bytes. */
	stop_proc_sigterm(d1, NULL, NULL);
	fd = open(db_path, O_RDWR);
	CHECK(fd >= 0);
	CHECK(pread(fd, saved_hdr, 32U, 0) == 32);
	memcpy(bad_hdr, saved_hdr, 32U);
	memcpy(bad_hdr, "OLDB0002", 8U);
	memcpy(bad_hdr + 16U, "OLDB0002", 8U);
	CHECK(pwrite(fd, bad_hdr, 32U, 0) == 32);
	(void)close(fd);
	CHECK(stat(db_path, &st1) == 0);
	CHECK(enqueue_local_change(home, ID_A, SAMPLE_OP_CREATE, "new-v2", "kept-during-v2", NULL) == 0);

	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "broken", -1, 5000) == 1);
	CHECK(wait_status_cond(w, ID_OK, "idle", 0, 5000) == 1);

	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_BLOCKED, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == ENOTSUP);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RETRY, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == ENOTSUP);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_DISCARD, "{\"account\":\"" ID_A "\",\"seq\":1}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == ENOTSUP);
	free(ans);

	CHECK(stat(db_path, &st2) == 0);
	CHECK(st1.st_size == st2.st_size && st1.st_mtime == st2.st_mtime);

	/* Restore OLDB0001 header -> queued incoming change is delivered once. */
	stop_proc_sigterm(d1, NULL, NULL);
	fd = open(db_path, O_RDWR);
	CHECK(fd >= 0);
	CHECK(pwrite(fd, saved_hdr, 32U, 0) == 32);
	(void)close(fd);

	CHECK(start_sample_daemon(home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 0, 5000) == 1);
	dl = mono_ms() + 4000;
	while (mono_ms() < dl) {
		(void)get_server_stats(main_ctrl_port, &created, &dups);
		if (created == base_created + 2)
			break;
		sleep_ms(30);
	}
	CHECK(created == base_created + 2 && dups == 0);

	ol_watch_close(w);
	stop_proc_sigterm(d1, NULL, NULL);
	stop_proc_sigterm(acct_pid, NULL, NULL);
}

/*
 * A sample daemon whose round waits in the session for a service that refused
 * it for two minutes: what a command asks for then has to be answered anyway.
 */
static void
start_waiting_round(
	const char *name,
	char *home,
	size_t room,
	pid_t *acct_pid,
	pid_t *daemon_pid,
	struct ol_watch **watch_out)
{
	char acct_sock[512];
	char acct_file[512];
	const char *kinds[1] = { "sample" };
	struct ol_watch *w;
	struct ol_status st;
	char *ans;
	int64_t before;
	int64_t after;
	int syncing;

	(void)snprintf(home, room, "%s/%s", work_dir, name);
	mkdir_p(home);
	(void)snprintf(acct_sock, sizeof(acct_sock), "%s/acct.sock", home);
	(void)snprintf(acct_file, sizeof(acct_file), "%s/accts.txt", home);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");

	reset_sample_server(main_ctrl_port, NULL, 1);
	start_acct_fake(acct_sock, acct_file, acct_pid);
	CHECK(start_sample_daemon(home, acct_sock, daemon_pid) == 0);
	(void)setenv("HOME", home, 1);

	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 0, 5000) == 1);

	/* The fetch is refused with a long wait: the round ends and the next one waits in the session. */
	reset_sample_server(main_ctrl_port,
		"{\"rules\":[{\"method\":\"GET\",\"path\":\"/v1/items/changes\",\"count\":null,\"do\":{\"status\":500,\"retry_after\":120}}]}",
		1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	CHECK(wait_status_cond(w, ID_A, "waiting", 0, 5000) == 1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_SYNC, "{}", 2000, &ans) == 0);
	free(ans);
	CHECK(wait_status_cond(w, ID_A, "syncing", 0, 5000) == 1);

	/* No request goes out and the round stays: it is in the session's gate. */
	before = get_server_requests(main_ctrl_port);
	sleep_ms(400);
	after = get_server_requests(main_ctrl_port);
	CHECK(before >= 1 && after == before);
	memset(&st, 0, sizeof(st));
	(void)ol_watch_get(w, 0U, &st);
	syncing = st.count == 1U && strcmp(st.accounts[0].phase, "syncing") == 0;
	CHECK(syncing);
	*watch_out = w;
}

static void
test_command_while_waiting(void)
{
	char home[256];
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	int64_t elapsed;
	int code;

	printf("== test_command_while_waiting\n");
	start_waiting_round("10", home, sizeof(home), &acct_pid, &d1, &w);

	ans = NULL;
	CHECK(send_sync_and_wait(w, SAMPLE_CTL_COMMAND, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	CHECK(json_has_int(ans, "command", 1) == 1);
	free(ans);

	/* The wait does not hold the stop either. */
	code = 0;
	elapsed = 0;
	stop_proc_sigterm(d1, &code, &elapsed);
	CHECK(code == 76);
	CHECK(elapsed <= 5000);

	ol_watch_close(w);
	stop_proc_sigterm(acct_pid, NULL, NULL);
	reset_sample_server(main_ctrl_port, NULL, 1);
}

static void
test_command_order(void)
{
	char home[256];
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	uint32_t request[20];
	uint32_t answered;
	size_t kind;
	size_t at;
	size_t done;
	int64_t deadline;
	int in_order;

	printf("== test_command_order\n");
	start_waiting_round("11", home, sizeof(home), &acct_pid, &d1, &w);

	for (at = 0U; at < 20U; at++) {
		request[at] = 0U;
		CHECK(ol_watch_send(w, 0U, SAMPLE_CTL_COMMAND, "{\"account\":\"" ID_A "\"}", &request[at]) == 0);
	}

	done = 0U;
	in_order = 1;
	deadline = mono_ms() + 5000;
	while (done < 20U && mono_ms() < deadline) {
		ans = NULL;
		if (ol_watch_answer(w, &kind, &answered, &ans) == 0) {
			sleep_ms(10);
			continue;
		}
		if (answered != request[done] || json_has_int(ans, "command", 1) != 1)
			in_order = 0;
		done++;
		free(ans);
	}
	CHECK(done == 20U);
	CHECK(in_order == 1);

	ol_watch_close(w);
	stop_proc_sigterm(d1, NULL, NULL);
	stop_proc_sigterm(acct_pid, NULL, NULL);
	reset_sample_server(main_ctrl_port, NULL, 1);
}

/* Serves a status until the watcher reports a change to the work named; 1 when it did. */
static int
serve_until_work(
	struct ol_control_server *server,
	struct ol_watch *watch,
	const char *json,
	size_t length,
	const struct ol_work *work,
	int timeout_ms)
{
	static struct ol_status status;
	struct ol_control_request request;
	struct pollfd descriptors[OL_CONTROL_CLIENTS_MAX + 2U];
	size_t count;
	int64_t deadline;
	int changed;

	deadline = mono_ms() + timeout_ms;
	while (mono_ms() < deadline) {
		count = ol_control_server_fill_poll(server, descriptors, OL_CONTROL_CLIENTS_MAX + 2U);
		if (count > 0U)
			(void)poll(descriptors, (nfds_t)count, 10);
		else
			sleep_ms(10);
		(void)ol_control_server_step(server, descriptors, count, mono_ms(), json, length);
		while (ol_control_server_take(server, &request) != 0) {
			(void)ol_control_server_reply_error(server, request.client_id, request.request, 0);
			free(request.json);
		}
		(void)ol_control_server_flush_watches(server, mono_ms(), json, length);
		changed = ol_watch_get(watch, 0U, &status);
		if (changed == 1 && status.running != 0 && status.count == 1U && ol_work_equal(&status.accounts[0].work, work) == 1)
			return 1;
	}

	return 0;
}

/* An account's work goes through the status JSON, and a change of it alone is told. */
static void
test_work_status(void)
{
	static struct ol_status status;
	struct ol_status_account account;
	struct ol_work none;
	struct ol_control_server *server;
	struct ol_watch *watch;
	const char *kinds[1] = { "sample" };
	char home[256];
	char directory[512];
	char path[600];
	char *json;
	char *again;
	const char *bad;
	size_t length;
	size_t again_length;

	printf("== test_work_status\n");
	ol_work_clear(&none);
	CHECK(none.listing == 0 && none.up_all == 0 && none.down_all == 0);
	CHECK(none.list_total == -1 && none.up_percent == -1 && none.down_percent == -1 && none.percent == -1);

	/* Without work the account's object has no member for it. */
	memset(&account, 0, sizeof(account));
	(void)snprintf(account.id, sizeof(account.id), "a1");
	(void)snprintf(account.phase, sizeof(account.phase), "syncing");
	account.total = -1;
	ol_work_clear(&account.work);
	json = NULL;
	CHECK(ol_status_to_json("sample", &account, 1U, &json, &length) == 0);
	CHECK(json != NULL && strstr(json, "\"work\"") == NULL);
	CHECK(json != NULL && ol_status_from_json(json, length, &status) == 0 && status.count == 1U);
	CHECK(ol_work_equal(&status.accounts[0].work, &none) == 1);
	free(json);

	/* A first list, whose whole is unknown. */
	account.work.listing = 1;
	account.work.first = 1;
	account.work.list_done = 120500;
	json = NULL;
	CHECK(ol_status_to_json("sample", &account, 1U, &json, &length) == 0);
	CHECK(json != NULL && strstr(json, "\"work\"") != NULL);
	CHECK(json != NULL && ol_status_from_json(json, length, &status) == 0 && status.count == 1U);
	CHECK(ol_work_equal(&status.accounts[0].work, &account.work) == 1);
	CHECK(ol_work_equal(&status.accounts[0].work, &none) == 0);
	CHECK(ol_work_list_percent(&account.work) == -1);
	free(json);

	/* A list again, with changes sent and files fetched beside it. */
	account.work.first = 0;
	account.work.list_total = 249300;
	account.work.up_files = 3;
	account.work.up_all = 12;
	account.work.up_percent = 45;
	account.work.down_files = 2;
	account.work.down_all = 8;
	account.work.down_percent = -1;
	account.work.percent = 38;
	json = NULL;
	CHECK(ol_status_to_json("sample", &account, 1U, &json, &length) == 0);
	CHECK(json != NULL && ol_status_from_json(json, length, &status) == 0 && status.count == 1U);
	CHECK(ol_work_equal(&status.accounts[0].work, &account.work) == 1);

	/* 120500 of 249300 is 48.3 percent; a list under way stops at 99. */
	CHECK(ol_work_list_percent(&account.work) == 48);
	account.work.list_done = 249300;
	CHECK(ol_work_list_percent(&account.work) == 99);
	account.work.list_done = 250000;
	CHECK(ol_work_list_percent(&account.work) == 99);
	account.work.listing = 0;
	CHECK(ol_work_list_percent(&account.work) == -1);

	/* A member that does not read leaves only its part out. */
	bad = "{\"accounts\":[{\"id\":\"a1\",\"work\":5}]}";
	CHECK(ol_status_from_json(bad, strlen(bad), &status) == 0);
	CHECK(status.count == 1U && ol_work_equal(&status.accounts[0].work, &none) == 1);
	bad = "{\"accounts\":[{\"id\":\"a1\",\"work\":{\"list\":[1],\"up\":[-1,2,300],\"percent\":300}}]}";
	CHECK(ol_status_from_json(bad, strlen(bad), &status) == 0);
	CHECK(status.count == 1U && ol_work_equal(&status.accounts[0].work, &none) == 1);
	bad = "{\"accounts\":[{\"id\":\"a1\",\"work\":{\"list\":[5,-1],\"up\":[1,2,300],\"down\":[1,2],\"percent\":300}}]}";
	CHECK(ol_status_from_json(bad, strlen(bad), &status) == 0 && status.count == 1U);
	CHECK(status.accounts[0].work.listing == 1 && status.accounts[0].work.list_done == 5);
	CHECK(status.accounts[0].work.up_all == 2 && status.accounts[0].work.up_percent == 99);
	CHECK(status.accounts[0].work.down_all == 0 && status.accounts[0].work.down_percent == -1);
	CHECK(status.accounts[0].work.percent == 99);

	/* A watcher hears of a change that is in the work alone. */
	(void)snprintf(home, sizeof(home), "%s/w", work_dir);
	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/sample", home);
	mkdir_p(directory);
	(void)snprintf(path, sizeof(path), "%s/control.sock", directory);
	(void)setenv("HOME", home, 1);
	server = NULL;
	CHECK(ol_control_server_open(path, "sample", &server) == 0);
	watch = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &watch) == 0);
	account.work.listing = 1;
	account.work.list_done = 100;
	account.work.up_percent = 45;
	free(json);
	json = NULL;
	CHECK(ol_status_to_json("sample", &account, 1U, &json, &length) == 0);
	if (server != NULL && watch != NULL && json != NULL) {
		CHECK(serve_until_work(server, watch, json, length, &account.work, 5000) == 1);
		account.work.list_done = 150;
		again = NULL;
		CHECK(ol_status_to_json("sample", &account, 1U, &again, &again_length) == 0);
		ol_control_server_notify_status(server);
		if (again != NULL)
			CHECK(serve_until_work(server, watch, again, again_length, &account.work, 5000) == 1);

		/* The same status again is no change. */
		ol_control_server_notify_status(server);
		if (again != NULL)
			CHECK(serve_until_work(server, watch, again, again_length, &account.work, 700) == 0);
		free(again);
	}
	free(json);
	ol_watch_close(watch);
	ol_control_server_close(server);
}
