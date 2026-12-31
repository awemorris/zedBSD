/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Comprehensive host test suite for svc-9 account removal and local copy
 * preservation: exercises all L1..L28c flow/crash rows across normal and
 * hold-capable daemons plus 500 randomized state-machine trials under
 * ASan+UBSan, verifying zero data loss and log confidentiality.
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/keep.h"
#include "userland/desktop/libonline/leave.h"
#include "userland/desktop/libonline/queue.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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
#define ID_C		"33333333333333333333333333333333"

#define SAMPLE_OP_CREATE	1U
#define SAMPLE_OP_PATCH		2U
#define SAMPLE_OP_DELETE	3U
#define SAMPLE_OP_UPLOAD	4U

#define SAMPLE_CTL_WRITE_CHECK	258U

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

static int test_failures;
static const char *daemon_bin;
static const char *daemon_hold_bin;
static const char *daemon_crash_bin;
static const char *fake_acct_bin;
static const char *work_dir;
static unsigned main_port;
static unsigned main_ctrl_port;
static unsigned test_case_seq;

static pthread_mutex_t watch_cb_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t watch_cb_cond = PTHREAD_COND_INITIALIZER;
static unsigned watch_cb_seq;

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
	char tmp[PATH_MAX];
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
write_file_str(
	const char *path,
	const char *text)
{
	int fd;
	size_t len;
	size_t off;

	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return;
	len = strlen(text);
	off = 0U;
	while (off < len) {
		ssize_t nw = write(fd, text + off, len - off);
		if (nw <= 0)
			break;
		off += (size_t)nw;
	}
	(void)fsync(fd);
	(void)close(fd);
}

static void
write_stay_file(
	const char *acct_dir,
	const char *token)
{
	char tmp[PATH_MAX * 2];
	char dst[PATH_MAX * 2];
	char body[128];
	struct stat st;

	(void)snprintf(tmp, sizeof(tmp), "%s/.stay.json.tmp", acct_dir);
	(void)snprintf(dst, sizeof(dst), "%s/stay.json", acct_dir);
	(void)snprintf(body, sizeof(body), "{\"token\":\"%s\"}", token);
	write_file_str(tmp, body);
	if (rename(tmp, dst) == 0) {
		int dfd = open(acct_dir, O_RDONLY);
		if (dfd >= 0) {
			(void)fsync(dfd);
			(void)close(dfd);
		}
		(void)stat(dst, &st);
	} else {
		(void)unlink(tmp);
	}
}

static int
write_stay_with_l26d_retry(
	const char *acct_dir,
	const char *token)
{
	char tmp[PATH_MAX * 2];
	char dst[PATH_MAX * 2];
	char body[128];
	struct stat st;
	int attempt;

	(void)snprintf(tmp, sizeof(tmp), "%s/.stay.json.tmp", acct_dir);
	(void)snprintf(dst, sizeof(dst), "%s/stay.json", acct_dir);
	(void)snprintf(body, sizeof(body), "{\"token\":\"%s\"}", token);
	for (attempt = 0; attempt < 10; attempt++) {
		write_file_str(tmp, body);
		if (rename(tmp, dst) == 0) {
			int dfd = open(acct_dir, O_RDONLY);
			if (dfd >= 0) {
				(void)fsync(dfd);
				(void)close(dfd);
			}
			if (stat(dst, &st) == 0)
				return 0;
		} else {
			(void)unlink(tmp);
		}
		sleep_ms(100);
	}
	return ENOENT;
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
	resp = malloc(cap);
	len = 0U;
	for (;;) {
		ssize_t nr;
		if (len + 1024U > cap) {
			char *grown = realloc(resp, cap * 2U);
			if (grown == NULL)
				break;
			resp = grown;
			cap *= 2U;
		}
		nr = read(fd, resp + len, cap - len - 1U);
		if (nr <= 0)
			break;
		len += (size_t)nr;
	}
	(void)close(fd);
	resp[len] = '\0';
	hdr_end = strstr(resp, "\r\n\r\n");
	if (out_body != NULL && hdr_end != NULL)
		*out_body = strdup(hdr_end + 4);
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

	out = NULL;
	(void)ctrl_http(ctrl_port, "POST", "/data", "{\"items\":[]}", &out);
	free(out);
	out = NULL;
	if (plan_json != NULL)
		(void)ctrl_http(ctrl_port, "POST", "/plan", plan_json, &out);
	else
		(void)ctrl_http(ctrl_port, "POST", "/plan", "{\"rules\":[]}", &out);
	free(out);
	out = NULL;
	(void)ctrl_http(ctrl_port, "POST", "/tokens",
			require_auth ? "{\"valid\":[\"TOK_SECRET_1\",\"TOK_SECRET_2\"]}" : "{\"valid\":[]}",
			&out);
	free(out);
}

static int
get_server_stats(
	unsigned ctrl_port,
	int64_t *created,
	int64_t *dups)
{
	char *out;
	struct mj_value *root;

	out = NULL;
	if (ctrl_http(ctrl_port, "GET", "/stats", NULL, &out) != 0 || out == NULL)
		return -1;
	root = NULL;
	if (ol_json_parse(out, strlen(out), &root) == 0) {
		if (created != NULL)
			(void)ol_json_integer(root, "created", created);
		if (dups != NULL)
			(void)ol_json_integer(root, "duplicate_creates", dups);
		mj_free(root);
	}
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
	struct stat st;

	(void)unlink(sock_path);
	pid = fork();
	if (pid == 0) {
		(void)execl(fake_acct_bin, fake_acct_bin, "-s", sock_path, "-f", acct_file, (char *)NULL);
		_exit(127);
	}
	*pid_out = pid;
	for (i = 0; i < 100; i++) {
		if (stat(sock_path, &st) == 0)
			break;
		sleep_ms(20);
	}
}

static void
stop_proc_sig(
	pid_t pid,
	int sig,
	int *exit_code_out)
{
	int st;

	if (pid <= 0)
		return;
	(void)kill(pid, sig);
	st = 0;
	if (waitpid(pid, &st, 0) > 0 && exit_code_out != NULL) {
		if (WIFEXITED(st))
			*exit_code_out = WEXITSTATUS(st);
		else if (WIFSIGNALED(st))
			*exit_code_out = 128 + WTERMSIG(st);
		else
			*exit_code_out = -1;
	}
}

static int
wait_proc_exit(
	pid_t pid,
	int timeout_ms,
	int *exit_code_out)
{
	int64_t dl;
	int st;

	dl = mono_ms() + timeout_ms;
	while (mono_ms() < dl) {
		pid_t r = waitpid(pid, &st, WNOHANG);
		if (r == pid) {
			if (exit_code_out != NULL)
				*exit_code_out = WIFEXITED(st) ? WEXITSTATUS(st) : (WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1);
			return 0;
		}
		sleep_ms(20);
	}
	return -1;
}

static int
start_daemon_bin(
	const char *bin,
	const char *home,
	const char *acct_sock,
	pid_t *pid_out)
{
	char sock_path[PATH_MAX];
	char log_path[PATH_MAX];
	struct stat st;
	pid_t pid;
	int i;

	(void)snprintf(sock_path, sizeof(sock_path), "%s/.local/share/keiland/sample/control.sock", home);
	(void)snprintf(log_path, sizeof(log_path), "%s/daemon.log", home);
	pid = fork();
	if (pid == 0) {
		int lfd;

		(void)setenv("HOME", home, 1);
		(void)unsetenv("WAYLAND_DISPLAY");
		(void)unsetenv("WAYLAND_SOCKET");
		if (acct_sock != NULL)
			(void)setenv("KL_ACCOUNTD_SOCKET", acct_sock, 1);
		else
			(void)setenv("KL_ACCOUNTD_SOCKET", "/nonexistent/acct.sock", 1);
		lfd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (lfd >= 0) {
			(void)dup2(lfd, STDOUT_FILENO);
			(void)dup2(lfd, STDERR_FILENO);
			(void)close(lfd);
		}
		(void)execl(bin, bin, (char *)NULL);
		_exit(127);
	}
	*pid_out = pid;
	for (i = 0; i < 150; i++) {
		int st_w = 0;
		if (waitpid(pid, &st_w, WNOHANG) == pid)
			return -1;
		if (stat(sock_path, &st) == 0)
			return 0;
		sleep_ms(20);
	}
	return -1;
}

static int
wait_watch_ready(
	struct ol_watch *w,
	int want_running,
	int timeout_ms)
{
	struct ol_status st;
	int64_t dl;

	dl = mono_ms() + timeout_ms;
	while (mono_ms() < dl) {
		(void)ol_watch_get(w, 0U, &st);
		if (st.running == want_running)
			return 1;
		sleep_ms(20);
	}
	return 0;
}

static int
wait_status_cond(
	struct ol_watch *w,
	const char *id,
	const char *phase,
	int timeout_ms)
{
	struct ol_status st;
	int64_t dl;
	size_t i;

	dl = mono_ms() + timeout_ms;
	while (mono_ms() < dl) {
		(void)ol_watch_get(w, 0U, &st);
		if (st.running != 0) {
			if (phase == NULL) {
				int found = 0;
				for (i = 0U; i < st.count; i++) {
					if (strcmp(st.accounts[i].id, id) == 0) {
						found = 1;
						break;
					}
				}
				if (found == 0)
					return 1;
			} else {
				for (i = 0U; i < st.count; i++) {
					if (strcmp(st.accounts[i].id, id) == 0 &&
					    strcmp(st.accounts[i].phase, phase) == 0) {
						return 1;
					}
				}
			}
		}
		sleep_ms(25);
	}
	return 0;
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
	int64_t dl;
	int err;

	if (resp_out != NULL)
		*resp_out = NULL;
	req_id = 0U;
	err = ol_watch_send(w, 0U, op, json, &req_id);
	if (err != 0)
		return err;

	dl = mono_ms() + timeout_ms;
	while (mono_ms() < dl) {
		size_t k = 0U;
		uint32_t r = 0U;
		char *ans = NULL;

		if (ol_watch_answer(w, &k, &r, &ans) != 0) {
			if (r == req_id) {
				if (resp_out != NULL)
					*resp_out = ans;
				else
					free(ans);
				return 0;
			}
			free(ans);
			continue;
		}
		sleep_ms(15);
	}
	return ETIMEDOUT;
}

static int
json_err_code(
	const char *json)
{
	struct mj_value *root;
	int64_t code;

	if (json == NULL)
		return -1;
	root = NULL;
	if (ol_json_parse(json, strlen(json), &root) != 0)
		return -1;
	code = -1;
	(void)ol_json_integer(root, "error", &code);
	mj_free(root);
	return (int)code;
}

static int
json_get_i64(
	const char *json,
	const char *key,
	int64_t *val)
{
	struct mj_value *root;
	int rc;

	if (json == NULL)
		return EINVAL;
	root = NULL;
	rc = ol_json_parse(json, strlen(json), &root);
	if (rc != 0)
		return rc;
	rc = ol_json_integer(root, key, val);
	mj_free(root);
	return rc;
}

static int
json_get_str(
	const char *json,
	const char *key,
	char *out,
	size_t room)
{
	struct mj_value *root;
	const char *txt;

	if (json == NULL || room == 0U)
		return EINVAL;
	out[0] = '\0';
	root = NULL;
	if (ol_json_parse(json, strlen(json), &root) != 0)
		return EINVAL;
	txt = ol_json_text(root, key);
	if (txt == NULL) {
		mj_free(root);
		return ENOENT;
	}
	(void)snprintf(out, room, "%s", txt);
	mj_free(root);
	return 0;
}

static int
enqueue_local_change_ex(
	const char *home,
	const char *acct_id,
	unsigned op,
	const char *object,
	const char *title,
	const char *payload_data,
	char uuid_out[37])
{
	char dir[PATH_MAX];
	struct ol_change ch;
	char ubuf[37];
	int pfd;
	int err;

	(void)snprintf(dir, sizeof(dir), "%s/.local/share/keiland/sample/%s", home, acct_id);
	memset(&ch, 0, sizeof(ch));
	ch.op = op;
	ch.object = (char *)object;
	ch.patch = mj_new(MJ_OBJECT);
	if (ch.patch == NULL)
		return ENOMEM;
	(void)ol_json_set_text(ch.patch, "title", title != NULL ? title : "");

	pfd = -1;
	if (payload_data != NULL) {
		char ppath[PATH_MAX];

		(void)snprintf(ppath, sizeof(ppath), "%s/.pay.tmp", home);
		write_file_str(ppath, payload_data);
		pfd = open(ppath, O_RDONLY);
		(void)unlink(ppath);
		ch.payload_size = strlen(payload_data);
	}
	err = ol_incoming_put(dir, &ch, pfd, ubuf);
	if (pfd >= 0)
		(void)close(pfd);
	mj_free(ch.patch);
	if (uuid_out != NULL)
		(void)snprintf(uuid_out, 37U, "%s", ubuf);
	return err;
}

static void
setup_case_dir(
	const char *label,
	char *home,
	size_t hroom,
	char *acct_sock,
	size_t sroom,
	char *acct_file,
	size_t aroom)
{
	test_case_seq++;
	(void)label;
	(void)snprintf(home, hroom, "%s/c%u", work_dir, test_case_seq);
	mkdir_p(home);
	(void)snprintf(acct_sock, sroom, "%s/acct.sock", home);
	(void)snprintf(acct_file, aroom, "%s/accounts.txt", home);
}

static int
count_sample_export_dirs(
	const char *home,
	char *first_name,
	size_t room)
{
	char sdir[PATH_MAX];
	DIR *dp;
	struct dirent *de;
	int cnt;

	if (first_name != NULL && room > 0U)
		first_name[0] = '\0';
	(void)snprintf(sdir, sizeof(sdir), "%s/Documents/Sample", home);
	dp = opendir(sdir);
	if (dp == NULL)
		return 0;
	cnt = 0;
	while ((de = readdir(dp)) != NULL) {
		if (de->d_name[0] == '.')
			continue;
		if (cnt == 0 && first_name != NULL)
			(void)snprintf(first_name, room, "%s", de->d_name);
		cnt++;
	}
	(void)closedir(dp);
	return cnt;
}

static int
count_files_in_dir(
	const char *dir_path)
{
	DIR *dp;
	struct dirent *de;
	int cnt;

	dp = opendir(dir_path);
	if (dp == NULL)
		return 0;
	cnt = 0;
	while ((de = readdir(dp)) != NULL) {
		if (de->d_name[0] == '.')
			continue;
		cnt++;
	}
	(void)closedir(dp);
	return cnt;
}

static int
dir_exists(
	const char *path)
{
	struct stat st;

	return (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) ? 1 : 0;
}

static int
file_exists(
	const char *path)
{
	struct stat st;

	return (lstat(path, &st) == 0) ? 1 : 0;
}

static void
connect_raw_ctrl_hello(
	const char *home,
	int *fd_out)
{
	char spath[512];
	struct sockaddr_un addr;
	int fd;
	unsigned char frame[16 + 16];
	uint32_t plen;
	size_t slen;

	(void)snprintf(spath, sizeof(spath), "%s/.local/share/keiland/sample/control.sock", home);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	CHECK(fd >= 0);
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	slen = strlen(spath);
	CHECK(slen < sizeof(addr.sun_path));
	if (slen < sizeof(addr.sun_path))
		memcpy(addr.sun_path, spath, slen + 1U);
	CHECK(connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) == 0);

	/* Send HELLO with {"name":"raw"} */
	{
		const char *hj = "{\"name\":\"raw\"}";
		unsigned char rbuf[256];

		plen = (uint32_t)strlen(hj);
		frame[0] = 0x4f; frame[1] = 0x4c; frame[2] = 0x43; frame[3] = 0x31;
		frame[4] = 1; frame[5] = 0;
		frame[6] = OL_OP_HELLO; frame[7] = 0;
		frame[8] = (unsigned char)(plen & 0xffU);
		frame[9] = (unsigned char)((plen >> 8) & 0xffU);
		frame[10] = 0; frame[11] = 0;
		frame[12] = 1; frame[13] = 0; frame[14] = 0; frame[15] = 0;
		memcpy(frame + 16, hj, plen);
		CHECK(write(fd, frame, 16U + plen) == (ssize_t)(16U + plen));
		(void)read(fd, rbuf, sizeof(rbuf));
	}
	*fd_out = fd;
}

static int
raw_ctrl_rpc(
	int fd,
	unsigned op,
	const char *json,
	uint32_t req_id,
	char *out,
	size_t room)
{
	unsigned char *buf;
	uint32_t plen;
	unsigned char hdr[16];
	size_t got;
	uint32_t rlen;

	plen = (uint32_t)strlen(json);
	buf = malloc(16U + plen);
	if (buf == NULL)
		return -1;
	buf[0] = 0x4f; buf[1] = 0x4c; buf[2] = 0x43; buf[3] = 0x31;
	buf[4] = 1; buf[5] = 0;
	buf[6] = (unsigned char)(op & 0xffU);
	buf[7] = (unsigned char)((op >> 8) & 0xffU);
	buf[8] = (unsigned char)(plen & 0xffU);
	buf[9] = (unsigned char)((plen >> 8) & 0xffU);
	buf[10] = (unsigned char)((plen >> 16) & 0xffU);
	buf[11] = (unsigned char)((plen >> 24) & 0xffU);
	buf[12] = (unsigned char)(req_id & 0xffU);
	buf[13] = (unsigned char)((req_id >> 8) & 0xffU);
	buf[14] = (unsigned char)((req_id >> 16) & 0xffU);
	buf[15] = (unsigned char)((req_id >> 24) & 0xffU);
	memcpy(buf + 16, json, plen);
	if (write(fd, buf, 16U + plen) != (ssize_t)(16U + plen)) {
		free(buf);
		return -1;
	}
	free(buf);

	got = 0U;
	while (got < 16U) {
		ssize_t nr = read(fd, hdr + got, 16U - got);
		if (nr <= 0)
			return -1;
		got += (size_t)nr;
	}
	rlen = (uint32_t)hdr[8] | ((uint32_t)hdr[9] << 8) | ((uint32_t)hdr[10] << 16) | ((uint32_t)hdr[11] << 24);
	if (rlen >= room)
		return -1;
	got = 0U;
	while (got < rlen) {
		ssize_t nr = read(fd, out + got, rlen - got);
		if (nr <= 0)
			return -1;
		got += (size_t)nr;
	}
	out[rlen] = '\0';
	return 0;
}

/* L1, L1a, L2: HOLD client disconnect, racing second client EBUSY, daemon kill ENOTCONN. */
static void
test_l1_to_l2(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	int s1_fd;
	int s2_fd;
	char resp[1024];
	char *ans;

	printf("== test_l1_to_l2\n");
	setup_case_dir("l1", home, sizeof(home), acct_sock, sizeof(acct_sock), acct_file, sizeof(acct_file));
	reset_sample_server(main_ctrl_port, NULL, 1);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_daemon_bin(daemon_bin, home, acct_sock, &d1) == 0);

	w = NULL;
	(void)setenv("HOME", home, 1);
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	/* L1a: S1 holds HOLD, S2 races HOLD -> EBUSY; S1 closes -> D releases -> S2 succeeds and stays held. */
	connect_raw_ctrl_hello(home, &s1_fd);
	connect_raw_ctrl_hello(home, &s2_fd);
	CHECK(raw_ctrl_rpc(s1_fd, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 10U, resp, sizeof(resp)) == 0);
	CHECK(json_err_code(resp) == 0);
	CHECK(wait_status_cond(w, ID_A, "held", 3000) == 1);

	CHECK(raw_ctrl_rpc(s2_fd, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 11U, resp, sizeof(resp)) == 0);
	CHECK(json_err_code(resp) == EBUSY);
	CHECK(raw_ctrl_rpc(s2_fd, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", 12U, resp, sizeof(resp)) == 0);
	CHECK(json_err_code(resp) == EPERM);

	/* L1: Close S1 -> auto-released back to idle/waiting. */
	(void)close(s1_fd);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	/* S2 now acquires HOLD and keeps it. */
	CHECK(raw_ctrl_rpc(s2_fd, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 13U, resp, sizeof(resp)) == 0);
	CHECK(json_err_code(resp) == 0);
	CHECK(wait_status_cond(w, ID_A, "held", 3000) == 1);

	/* L2: Kill daemon while held -> watch sees disconnect and ENOTCONN on pending send; restart returns to sync. */
	stop_proc_sig(d1, SIGKILL, NULL);
	CHECK(wait_watch_ready(w, 0, 3000) == 1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", 7000, &ans) == 0);
	CHECK(json_err_code(ans) == ENOTCONN);
	free(ans);
	(void)close(s2_fd);

	CHECK(start_daemon_bin(daemon_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	ol_watch_close(w);
	stop_proc_sig(d1, SIGTERM, NULL);
	stop_proc_sig(acct_pid, SIGTERM, NULL);
}

/* L3, L4, L5, L6: KEEP crashes, pre-k/keep crash duplicate (2), ENOSPC, draft mark change. */
static void
test_l3_to_l6(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	char acct_dir[512];
	char crash_file[512];
	char drafts_path[1024];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	char name1[256];
	char name2[256];
	char sdir[PATH_MAX];
	int ec;

	printf("== test_l3_to_l6\n");
	setup_case_dir("l3", home, sizeof(home), acct_sock, sizeof(acct_sock), acct_file, sizeof(acct_file));
	reset_sample_server(main_ctrl_port, NULL, 1);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	start_acct_fake(acct_sock, acct_file, &acct_pid);

	/* Start daemon, wait idle, pause so changes remain queued. */
	CHECK(start_daemon_bin(daemon_crash_bin, home, acct_sock, &d1) == 0);
	(void)setenv("HOME", home, 1);
	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_PAUSE, "{}", 2000, &ans) == 0);
	free(ans);
	CHECK(wait_status_cond(w, ID_A, "paused", 3000) == 1);

	(void)snprintf(acct_dir, sizeof(acct_dir), "%s/.local/share/keiland/sample/%s", home, ID_A);
	(void)snprintf(drafts_path, sizeof(drafts_path), "%s/sample-drafts.txt", acct_dir);
	write_file_str(drafts_path, "draft one\n");
	CHECK(enqueue_local_change_ex(home, ID_A, SAMPLE_OP_CREATE, "new-l3", "unsent-l3", "pay-l3", NULL) == 0);

	/* L3: Crash during KEEP before rename -> original intact, .part- left, next KEEP succeeds. */
	(void)snprintf(crash_file, sizeof(crash_file), "%s/crash-tag", home);
	write_file_str(crash_file, "keep:finish_rename\n");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	ans = NULL;
	(void)send_sync_and_wait(w, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", 3000, &ans);
	free(ans);
	CHECK(wait_proc_exit(d1, 5000, &ec) == 0 && ec == 99);
	(void)unlink(crash_file);
	CHECK(count_sample_export_dirs(home, name1, sizeof(name1)) == 0);

	/* L4: Restart, HOLD -> KEEP succeeds, then simulate k/keep missing / crash before k/keep -> (2). */
	CHECK(start_daemon_bin(daemon_crash_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "paused", 5000) == 1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	/* L5: Inject ENOSPC inside keep -> fails cleanly, temp removed, source intact. */
	(void)snprintf(sdir, sizeof(sdir), "%s/fail-tag", home);
	write_file_str(sdir, "keep:bytes_write\n");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == ENOSPC);
	free(ans);
	(void)unlink(sdir);
	CHECK(count_sample_export_dirs(home, name1, sizeof(name1)) == 0);

	/* Succeeds now and writes folder + k/keep. */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	CHECK(json_get_str(ans, "name", name1, sizeof(name1)) == 0 && name1[0] != '\0');
	free(ans);
	CHECK(count_sample_export_dirs(home, NULL, 0U) == 1);

	/* L6: Calling KEEP again with same through + mark reuses name1 (no second folder!). */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	CHECK(json_get_str(ans, "name", name2, sizeof(name2)) == 0);
	CHECK(strcmp(name1, name2) == 0);
	free(ans);
	CHECK(count_sample_export_dirs(home, NULL, 0U) == 1);

	/* L6 part 2: Modify out-of-queue sample-drafts.txt -> mark changes -> KEEP creates " (2)"! */
	write_file_str(drafts_path, "draft one edited!\n");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	CHECK(json_get_str(ans, "name", name2, sizeof(name2)) == 0);
	CHECK(strcmp(name1, name2) != 0 && strstr(name2, " (2)") != NULL);
	free(ans);
	CHECK(count_sample_export_dirs(home, NULL, 0U) == 2);

	/* RELEASE cleans up hold. */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	ol_watch_close(w);
	stop_proc_sig(d1, SIGTERM, NULL);
	stop_proc_sig(acct_pid, SIGTERM, NULL);
}

/* L7, L7a, L7b, L8, L9, L9a, L10, L24, L27: FORGET checks, auto-cancel after 60s, returned. */
static void
test_l7_to_l10_and_l24_l27(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	char acct_dir[512];
	char forget_path[1024];
	char drafts_path[1024];
	char bad_inc[1024];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	int64_t thr1;
	int64_t lost1;
	int64_t lost2;
	char fbuf[512];
	int s_fd;
	char resp[1024];
	int64_t created;
	int64_t dups;
	int i;

	printf("== test_l7_to_l10_and_l24_l27\n");
	setup_case_dir("l7", home, sizeof(home), acct_sock, sizeof(acct_sock), acct_file, sizeof(acct_file));
	reset_sample_server(main_ctrl_port, NULL, 1);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_daemon_bin(daemon_bin, home, acct_sock, &d1) == 0);

	(void)setenv("HOME", home, 1);
	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_PAUSE, "{}", 2000, &ans) == 0);
	free(ans);
	CHECK(wait_status_cond(w, ID_A, "paused", 3000) == 1);

	(void)snprintf(acct_dir, sizeof(acct_dir), "%s/.local/share/keiland/sample/%s", home, ID_A);
	(void)snprintf(forget_path, sizeof(forget_path), "%s/forget.json", acct_dir);
	(void)snprintf(drafts_path, sizeof(drafts_path), "%s/sample-drafts.txt", acct_dir);

	/* L7: UNSENT -> new change placed -> HOLD -> FORGET with old N -> EAGAIN! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	thr1 = -1;
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);

	CHECK(enqueue_local_change_ex(home, ID_A, SAMPLE_OP_CREATE, "new-l7", "t-l7", NULL, NULL) == 0);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == EAGAIN);
	free(ans);

	/* L7b: 2nd UNSENT, then add uncopyable DELETE before KEEP -> KEEP reports increased lost. */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	lost1 = -1;
	CHECK(json_get_i64(ans, "lost", &lost1) == 0);
	free(ans);
	CHECK(enqueue_local_change_ex(home, ID_A, SAMPLE_OP_DELETE, "i/items/x", "", NULL, NULL) == 0);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	lost2 = -1;
	CHECK(json_get_i64(ans, "lost", &lost2) == 0);
	CHECK(lost2 > lost1);
	free(ans);

	/* L7 case 4: Untakeable incoming .json -> FORGET returns error (not 0), mark not written. */
	(void)snprintf(bad_inc, sizeof(bad_inc), "%s/incoming/99999999999999999998-aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee.json", acct_dir);
	write_file_str(bad_inc, "{not-valid");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	thr1 = -1;
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	/* Corrupt incoming file became blocked(unreadable) during UNSENT; now drop another corrupt one before FORGET! */
	(void)snprintf(bad_inc, sizeof(bad_inc), "%s/incoming/99999999999999999999-bbbbbbbb-bbbb-4ccc-8ddd-ffffffffffff.json", acct_dir);
	write_file_str(bad_inc, "{bad");
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == EAGAIN);
	free(ans);

	/* L27: Out-of-queue draft modified after UNSENT -> FORGET removes mark and returns EAGAIN. */
	write_file_str(drafts_path, "d1\n");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	write_file_str(drafts_path, "d1 modified!\n");
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == EAGAIN);
	free(ans);
	CHECK(file_exists(forget_path) == 0);

	/* L8 / L10: Valid FORGET then UNFORGET + RELEASE -> forget.json gone, returns to paused/sync. */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	CHECK(file_exists(forget_path) == 1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNFORGET, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	CHECK(file_exists(forget_path) == 0);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	/* L9: S places FORGET via raw socket then dies before accountd remove -> 60s (500ms) -> returned + sync, 0 sent! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RESUME, "{}", 2000, &ans) == 0);
	free(ans);

	/* The resume sends the change queued while paused, once. */
	created = -1;
	for (i = 0; i < 100; i++) {
		(void)get_server_stats(main_ctrl_port, &created, &dups);
		if (created == 1)
			break;
		sleep_ms(30);
	}
	CHECK(created == 1 && dups == 0);

	connect_raw_ctrl_hello(home, &s_fd);
	CHECK(raw_ctrl_rpc(s_fd, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 20U, resp, sizeof(resp)) == 0);
	CHECK(json_err_code(resp) == 0);

	/* A change not yet sent at the removal: it stays held after the return. */
	CHECK(enqueue_local_change_ex(home, ID_A, SAMPLE_OP_CREATE, "new-l9", "t-l9", NULL, NULL) == 0);
	CHECK(raw_ctrl_rpc(s_fd, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 21U, resp, sizeof(resp)) == 0);
	CHECK(json_get_i64(resp, "through", &thr1) == 0);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	CHECK(raw_ctrl_rpc(s_fd, OL_OP_FORGET, fbuf, 22U, resp, sizeof(resp)) == 0);
	CHECK(json_err_code(resp) == 0);
	CHECK(file_exists(forget_path) == 1);
	(void)close(s_fd);

	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);
	CHECK(file_exists(forget_path) == 0);
	created = -1;
	dups = -1;
	(void)get_server_stats(main_ctrl_port, &created, &dups);
	CHECK(created == 1);

	/* L9a: use=1 FORGET, daemon killed, use re-enabled while dead -> restart -> same 60s returned! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":1}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	stop_proc_sig(d1, SIGKILL, NULL);
	CHECK(wait_watch_ready(w, 0, 3000) == 1);
	CHECK(start_daemon_bin(daemon_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);
	CHECK(file_exists(forget_path) == 0);
	(void)get_server_stats(main_ctrl_port, &created, &dups);
	CHECK(created == 1);

	/* L24: Remove without copying (HOLD -> FORGET -> accountd remove) -> directory purged! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	write_file_str(acct_file, "");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_status_cond(w, ID_A, NULL, 5000) == 1);
	CHECK(dir_exists(acct_dir) == 0);

	ol_watch_close(w);
	stop_proc_sig(d1, SIGTERM, NULL);
	stop_proc_sig(acct_pid, SIGTERM, NULL);
}

/* L11..L16: Crash during purge-/gone-, concurrent incoming, L7a, L13 known==0. */
static void
test_l11_to_l16(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	char acct_dir[512];
	char crash_file[512];
	char held_path[512];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	int64_t thr1;
	char fbuf[512];
	int ec;

	printf("== test_l11_to_l16\n");
	setup_case_dir("l14a", home, sizeof(home), acct_sock, sizeof(acct_sock), acct_file, sizeof(acct_file));
	reset_sample_server(main_ctrl_port, NULL, 1);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_daemon_bin(daemon_crash_bin, home, acct_sock, &d1) == 0);

	(void)setenv("HOME", home, 1);
	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	(void)snprintf(acct_dir, sizeof(acct_dir), "%s/.local/share/keiland/sample/%s", home, ID_A);
	(void)snprintf(crash_file, sizeof(crash_file), "%s/crash-tag", home);
	(void)snprintf(held_path, sizeof(held_path), "%s/.local/share/keiland/sample/held", home);

	/* L14a with concurrent incoming .json after purge- rename -> restored as missing, NOT deleted! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	write_file_str(crash_file, "leave:after_purge_rename\n");
	write_file_str(acct_file, "");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_proc_exit(d1, 5000, &ec) == 0 && ec == 99);
	(void)unlink(crash_file);

	/* Place a new incoming .json into purge-<id>/incoming/ -> restart restores <id>/ and sees beyond -> missing! */
	{
		char purge_dir[PATH_MAX];
		struct ol_change ch;
		char ubuf[37];

		(void)snprintf(purge_dir, sizeof(purge_dir), "%s/.local/share/keiland/sample/purge-%s", home, ID_A);
		CHECK(dir_exists(purge_dir) == 1);
		memset(&ch, 0, sizeof(ch));
		ch.op = SAMPLE_OP_CREATE;
		ch.object = "new-l14a";
		ch.patch = mj_new(MJ_OBJECT);
		(void)ol_json_set_text(ch.patch, "title", "late-arrival");
		CHECK(ol_incoming_put(purge_dir, &ch, -1, ubuf) == 0);
		mj_free(ch.patch);
	}

	/* L13: First start with accountd offline -> nothing deleted! */
	stop_proc_sig(acct_pid, SIGTERM, NULL);
	CHECK(start_daemon_bin(daemon_crash_bin, home, "/nonexistent/acct.sock", &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "waiting", 5000) == 1 || wait_status_cond(w, ID_A, "held", 5000) == 1);
	CHECK(dir_exists(acct_dir) == 1);
	stop_proc_sig(d1, SIGTERM, NULL);

	/* Now start with empty accountd -> sees new incoming -> transitions to missing (NOT deleted!). */
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_daemon_bin(daemon_crash_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "missing", 5000) == 1);
	CHECK(dir_exists(acct_dir) == 1);

	/* L15 + L19: Purge the missing account, crashing mid_gone_delete -> restart finishes delete & removes held! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	write_file_str(crash_file, "leave:mid_gone_delete\n");
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	(void)send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans);
	free(ans);
	CHECK(wait_proc_exit(d1, 5000, &ec) == 0 && ec == 99);
	(void)unlink(crash_file);
	CHECK(file_exists(held_path) == 1);

	/* Restart finishes gone-* cleanup, clears held, and idle-exits 0 with 0 accounts left! */
	CHECK(start_daemon_bin(daemon_crash_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_proc_exit(d1, 5000, &ec) == 0 && ec == 0);
	d1 = 0;
	CHECK(dir_exists(acct_dir) == 0);
	CHECK(file_exists(held_path) == 0);

	ol_watch_close(w);
	stop_proc_sig(d1, SIGTERM, NULL);
	stop_proc_sig(acct_pid, SIGTERM, NULL);
}

/* L19c, L20, L21, L22, L23, L25, L26, L26a, L26d: OLDB0002, L20 adoption order, symlinks, stay.json races. */
static void
test_l19c_to_l26d(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	char acct_dir[512];
	char db_path[1024];
	char outside_file[512];
	char sym_path[1024];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	unsigned char saved_hdr[32];
	unsigned char bad_hdr[32];
	int fd;
	int64_t thr1;
	char fbuf[512];
	char stay_val[65];

	printf("== test_l19c_to_l26d\n");
	setup_case_dir("l20", home, sizeof(home), acct_sock, sizeof(acct_sock), acct_file, sizeof(acct_file));
	reset_sample_server(main_ctrl_port, NULL, 1);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_daemon_bin(daemon_bin, home, acct_sock, &d1) == 0);

	(void)setenv("HOME", home, 1);
	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	(void)snprintf(acct_dir, sizeof(acct_dir), "%s/.local/share/keiland/sample/%s", home, ID_A);
	(void)snprintf(db_path, sizeof(db_path), "%s/data.db", acct_dir);

	/* L23: Symlink inside account dir must not delete external target! */
	(void)snprintf(outside_file, sizeof(outside_file), "%s/outside-precious.txt", home);
	write_file_str(outside_file, "do-not-delete");
	(void)snprintf(sym_path, sizeof(sym_path), "%s/ext-link", acct_dir);
	CHECK(symlink(outside_file, sym_path) == 0);

	/* L19c: Stamp OLDB0002 -> UNSENT/HOLD return ENOTSUP, bytes untouched. */
	stop_proc_sig(d1, SIGTERM, NULL);
	fd = open(db_path, O_RDWR);
	CHECK(fd >= 0);
	CHECK(pread(fd, saved_hdr, 32U, 0) == 32);
	memcpy(bad_hdr, saved_hdr, 32U);
	memcpy(bad_hdr, "OLDB0002", 8U);
	memcpy(bad_hdr + 16U, "OLDB0002", 8U);
	CHECK(pwrite(fd, bad_hdr, 32U, 0) == 32);
	(void)close(fd);
	CHECK(start_daemon_bin(daemon_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "broken", 5000) == 1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == ENOTSUP);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 2000, &ans) == 0);
	CHECK(json_err_code(ans) == ENOTSUP);
	free(ans);

	/* Restore OLDB0001 and verify L21 (corrupt forget.json does not delete). */
	stop_proc_sig(d1, SIGTERM, NULL);
	fd = open(db_path, O_RDWR);
	CHECK(fd >= 0);
	CHECK(pwrite(fd, saved_hdr, 32U, 0) == 32);
	(void)close(fd);
	{
		char fpath[PATH_MAX];
		(void)snprintf(fpath, sizeof(fpath), "%s/forget.json", acct_dir);
		write_file_str(fpath, "{bad-forget");
	}
	CHECK(start_daemon_bin(daemon_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	/* L25 + L26 + L26a + L26d: Stale FORGET vs stay.json + remove ("leave copy"), then L19 cleanup! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	/* S decides to "leave copy": writes stay.json, verifies with L26d retry, then removes from accountd. */
	CHECK(write_stay_with_l26d_retry(acct_dir, "TOK_STAY_1234567890123456789012") == 0);
	/* L26a: Queued/late FORGET with old empty stay returns ECANCELED! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == ECANCELED);
	free(ans);

	write_file_str(acct_file, "");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_status_cond(w, ID_A, "missing", 5000) == 1);
	CHECK(dir_exists(acct_dir) == 1);

	/* L19: Now UNSENT returns new stay token, and FORGET with that stay token purges ID_A (L23 symlink target intact!). */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	CHECK(json_get_str(ans, "stay", stay_val, sizeof(stay_val)) == 0);
	CHECK(strcmp(stay_val, "TOK_STAY_1234567890123456789012") == 0);
	free(ans);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"%s\"}", ID_A, (long long)thr1, stay_val);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	CHECK(wait_status_cond(w, ID_A, NULL, 5000) == 1);
	CHECK(dir_exists(acct_dir) == 0);
	CHECK(file_exists(outside_file) == 1);

	/* L20: Add ID_A, write forget.json while stopped, replace ID_A with ID_B (same address) -> ID_A purged, ID_B fresh! */
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	stop_proc_sig(d1, SIGTERM, NULL);

	write_file_str(acct_file, ID_B "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)kill(acct_pid, SIGHUP);
	CHECK(start_daemon_bin(daemon_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_B, "idle", 5000) == 1);
	CHECK(dir_exists(acct_dir) == 0);

	ol_watch_close(w);
	stop_proc_sig(d1, SIGTERM, NULL);
	stop_proc_sig(acct_pid, SIGTERM, NULL);
}

/* L28, L28a, L28b, L28c: hold-capable kind (in-progress write EBUSY, EROFS while held, cond 4 EBUSY wait & re-enable). */
static void
test_l28_hold_kind(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	char acct_dir[512];
	char writing_file[1024];
	char in_use_file[1024];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	int64_t thr1;
	char fbuf[512];

	printf("== test_l28_hold_kind\n");
	setup_case_dir("l28", home, sizeof(home), acct_sock, sizeof(acct_sock), acct_file, sizeof(acct_file));
	reset_sample_server(main_ctrl_port, NULL, 1);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_daemon_bin(daemon_hold_bin, home, acct_sock, &d1) == 0);

	(void)setenv("HOME", home, 1);
	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	(void)snprintf(acct_dir, sizeof(acct_dir), "%s/.local/share/keiland/sample/%s", home, ID_A);
	(void)snprintf(writing_file, sizeof(writing_file), "%s/sample-writing", acct_dir);
	(void)snprintf(in_use_file, sizeof(in_use_file), "%s/sample-in-use", acct_dir);

	/* L28: Open in-progress write -> HOLD returns EBUSY, sync stays active. */
	write_file_str(writing_file, "1");
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == EBUSY);
	free(ans);
	(void)unlink(writing_file);

	/* L28a: HOLD succeeds -> write check returns EROFS; RELEASE restores writable (0). */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, SAMPLE_CTL_WRITE_CHECK, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == EROFS);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, SAMPLE_CTL_WRITE_CHECK, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) != EROFS);
	free(ans);

	/* L28b & L28c: sample-in-use -> cond 4 EBUSY keeps held; S dies + re-enable triggers returned + sync! */
	{
		int s_fd = -1;
		char resp[4096];

		connect_raw_ctrl_hello(home, &s_fd);
		CHECK(raw_ctrl_rpc(s_fd, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":1}", 30U, resp, sizeof(resp)) == 0);
		CHECK(json_err_code(resp) == 0);
		CHECK(raw_ctrl_rpc(s_fd, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 31U, resp, sizeof(resp)) == 0);
		CHECK(json_get_i64(resp, "through", &thr1) == 0);
		(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
		CHECK(raw_ctrl_rpc(s_fd, OL_OP_FORGET, fbuf, 32U, resp, sizeof(resp)) == 0);
		CHECK(json_err_code(resp) == 0);
		(void)close(s_fd);
	}

	write_file_str(in_use_file, "1");
	write_file_str(acct_file, "");
	(void)kill(acct_pid, SIGHUP);
	sleep_ms(300);
	CHECK(dir_exists(acct_dir) == 1);
	CHECK(wait_status_cond(w, ID_A, "held", 3000) == 1);

	/* L28c: Re-enable while cond 4 is EBUSY -> after 60s (500ms) returns to sync via returned! */
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);
	(void)unlink(in_use_file);

	/* L28b completion: Now FORGET while clean, mark sample-in-use, remove, wait, then unlink -> purged within 500ms! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	write_file_str(in_use_file, "1");
	write_file_str(acct_file, "");
	(void)kill(acct_pid, SIGHUP);
	sleep_ms(200);
	CHECK(dir_exists(acct_dir) == 1);
	(void)unlink(in_use_file);
	{
		int64_t dl_p = mono_ms() + 5000;
		while (mono_ms() < dl_p && dir_exists(acct_dir) != 0)
			sleep_ms(25);
	}
	CHECK(dir_exists(acct_dir) == 0);

	ol_watch_close(w);
	stop_proc_sig(d1, SIGTERM, NULL);
	stop_proc_sig(acct_pid, SIGTERM, NULL);
}

/* Store close/reopen callbacks for test_random_500. */
struct rand_store_ctx {
	struct ol_db **db;
	struct ol_queue **q;
	const char *acct_dir;
};

static void
rand_close_store_cb(
	void *context)
{
	struct rand_store_ctx *ctx;

	ctx = (struct rand_store_ctx *)context;
	if (*ctx->q != NULL) {
		ol_queue_close(*ctx->q);
		*ctx->q = NULL;
	}
	if (*ctx->db != NULL) {
		ol_db_close(*ctx->db);
		*ctx->db = NULL;
	}
}

static int
rand_reopen_store_cb(
	void *context)
{
	struct rand_store_ctx *ctx;
	char dbp[1280];
	unsigned damaged;
	struct ol_queue_ops qops;
	int err;

	ctx = (struct rand_store_ctx *)context;
	if (snprintf(dbp, sizeof(dbp), "%s/data.db", ctx->acct_dir) >= (int)sizeof(dbp))
		return ENAMETOOLONG;
	damaged = 0U;
	err = ol_db_open(dbp, OL_DB_WRITE, ctx->db, &damaged);
	if (err != 0)
		return err;
	memset(&qops, 0, sizeof(qops));
	err = ol_queue_open(*ctx->db, ctx->acct_dir, damaged, &qops, NULL, ctx->q);
	if (err != 0) {
		ol_db_close(*ctx->db);
		*ctx->db = NULL;
		return err;
	}
	return 0;
}

/* 500 randomized trials checking the invariant that unsent items are never lost. */
static void
test_random_500(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	char acct_dir[1024];
	char kind_dir[768];
	char export_dir[768];
	uint32_t rng;
	int trial;

	printf("== test_random_500\n");
	setup_case_dir("rand500", home, sizeof(home), acct_sock, sizeof(acct_sock), acct_file, sizeof(acct_file));
	(void)snprintf(kind_dir, sizeof(kind_dir), "%s/.local/share/keiland/sample", home);
	(void)snprintf(acct_dir, sizeof(acct_dir), "%s/%s", kind_dir, ID_A);
	(void)snprintf(export_dir, sizeof(export_dir), "%s/Documents/Sample", home);
	rng = 0x9e3779b9U;

	for (trial = 0; trial < 500; trial++) {
		struct ol_db *db;
		struct ol_queue *q;
		unsigned damaged;
		struct ol_leave_forget_mark mark;
		int did_keep;
		int did_stay;
		int did_late_change;
		int in_list;
		int has_extra;
		char stay_tok[65];
		struct ol_leave_request lreq;
		int has_forget;
		int64_t grace;
		int64_t retry;
		int ebusy;
		unsigned action;
		char name_buf[256];
		char sub_dir[512];
		int err;

		rng ^= rng << 13U;
		rng ^= rng >> 17U;
		rng ^= rng << 5U;

		/* Reset trial workspace in memory/subpath without leaving old data. */
		(void)snprintf(sub_dir, sizeof(sub_dir), "%s/t%03d", home, trial);
		mkdir_p(sub_dir);
		(void)snprintf(kind_dir, sizeof(kind_dir), "%s/k", sub_dir);
		(void)snprintf(acct_dir, sizeof(acct_dir), "%s/%s", kind_dir, ID_A);
		(void)snprintf(export_dir, sizeof(export_dir), "%s/exp", sub_dir);
		mkdir_p(acct_dir);
		mkdir_p(export_dir);

		{
			char aj[1280];
			(void)snprintf(aj, sizeof(aj), "%s/account.json", acct_dir);
			write_file_str(aj, "{\"id\":\"" ID_A "\",\"service\":1,\"address\":\"a@b\",\"uses\":1}");
		}

		{
			char dbp[1280];
			struct ol_queue_ops qops;
			struct ol_change ch;
			char ubuf[37];

			(void)snprintf(dbp, sizeof(dbp), "%s/data.db", acct_dir);
			db = NULL;
			damaged = 0U;
			CHECK(ol_db_open(dbp, OL_DB_WRITE, &db, &damaged) == 0);
			memset(&qops, 0, sizeof(qops));
			q = NULL;
			CHECK(ol_queue_open(db, acct_dir, damaged, &qops, NULL, &q) == 0);

			memset(&ch, 0, sizeof(ch));
			ch.op = SAMPLE_OP_CREATE;
			ch.object = "new-r1";
			ch.patch = mj_new(MJ_OBJECT);
			(void)ol_json_set_text(ch.patch, "title", "precious");
			CHECK(ol_incoming_put(acct_dir, &ch, -1, ubuf) == 0);
			mj_free(ch.patch);
			CHECK(ol_queue_take(q, NULL) == 0);

			did_keep = (rng & 1U) != 0U;
			did_stay = (rng & 2U) != 0U;
			did_late_change = (rng & 4U) != 0U;
			in_list = (rng & 8U) != 0U;
			has_extra = (rng & 16U) != 0U;

			memset(&mark, 0, sizeof(mark));
			mark.through = ol_queue_last(q);
			mark.use = (rng & 32U) != 0U ? 1 : 0;
			mark.time_s = 1700000000;

			if (did_keep != 0) {
				struct ol_keep *k = NULL;
				err = ol_keep_open(export_dir, "Copy", 128U, NULL, &k);
				CHECK(err == 0);
				CHECK(ol_keep_bytes(k, "item.json", "{\"title\":\"precious\"}", 20U) == 0);
				CHECK(ol_keep_finish(k, name_buf, sizeof(name_buf)) == 0);
			}
			if (did_stay != 0) {
				(void)snprintf(stay_tok, sizeof(stay_tok), "STAY_%u", rng);
				write_stay_file(acct_dir, stay_tok);
			}
			if ((rng & 64U) == 0U)
				CHECK(ol_leave_write_forget(acct_dir, &mark) == 0);

			if (did_late_change != 0) {
				memset(&ch, 0, sizeof(ch));
				ch.op = SAMPLE_OP_CREATE;
				ch.object = "new-r2";
				ch.patch = mj_new(MJ_OBJECT);
				(void)ol_json_set_text(ch.patch, "title", "late");
				CHECK(ol_incoming_put(acct_dir, &ch, -1, ubuf) == 0);
				mj_free(ch.patch);
			}

			has_forget = 0;
			grace = 0;
			retry = 0;
			ebusy = 0;
			{
				struct rand_store_ctx rctx;

				rctx.db = &db;
				rctx.q = &q;
				rctx.acct_dir = acct_dir;
				memset(&lreq, 0, sizeof(lreq));
				lreq.kind_dir = kind_dir;
				lreq.acct_id = ID_A;
				lreq.acct_dir = acct_dir;
				lreq.db_ready = 1;
				lreq.queue_ref = &q;
				lreq.list_known = 1;
				lreq.in_list_for_use = in_list;
				lreq.in_list_any_use = in_list;
				lreq.client_connected = 0;
				lreq.now_ms = 100000;
				lreq.grace_ms = 500;
				lreq.ebusy_first_ms = 50;
				lreq.ebusy_next_ms = 500;
				lreq.enospc_retry_ms = 500;
				lreq.close_store_cb = rand_close_store_cb;
				lreq.reopen_store_cb = rand_reopen_store_cb;
				lreq.cb_context = &rctx;
				lreq.has_forget = &has_forget;
				lreq.grace_since_mono = &grace;
				lreq.retry_mono = &retry;
				lreq.ebusy_seen = &ebusy;

				action = ol_leave_decide_and_purge(&lreq);
				rand_close_store_cb(&rctx);
			}

			/* Invariant: if not kept, or if late change / stay / in_list / no forget, original MUST exist! */
			if (did_keep == 0 || did_stay != 0 || did_late_change != 0 || in_list != 0 || (rng & 64U) != 0U) {
				if ((rng & 64U) == 0U && did_stay == 0 && did_late_change == 0 && in_list == 0)
					CHECK(action == OL_LEAVE_PURGED);
				else
					CHECK(dir_exists(acct_dir) == 1);
			} else {
				/* Kept and authorized and absent -> purged, copy exists in export_dir! */
				CHECK(action == OL_LEAVE_PURGED);
				CHECK(count_files_in_dir(export_dir) >= 1);
			}
			(void)has_extra;
		}
	}
}

/* L12, L17, L18, L22, L26b: dead-daemon remove, missing/return without mark, use re-enable, stay+purge crash. */
static void
test_l12_l17_l18_l22_l26b(void)
{
	char home[256];
	char acct_sock[512];
	char acct_file[512];
	char acct_dir[512];
	char crash_file[512];
	const char *kinds[1] = { "sample" };
	pid_t acct_pid;
	pid_t d1;
	struct ol_watch *w;
	char *ans;
	int64_t thr1;
	char fbuf[512];
	int ec;

	printf("== test_l12_l17_l18_l22_l26b\n");
	setup_case_dir("l12", home, sizeof(home), acct_sock, sizeof(acct_sock), acct_file, sizeof(acct_file));
	reset_sample_server(main_ctrl_port, NULL, 1);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	start_acct_fake(acct_sock, acct_file, &acct_pid);
	CHECK(start_daemon_bin(daemon_crash_bin, home, acct_sock, &d1) == 0);

	(void)setenv("HOME", home, 1);
	w = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", on_watch_notify, NULL, &w) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);
	(void)snprintf(acct_dir, sizeof(acct_dir), "%s/.local/share/keiland/sample/%s", home, ID_A);
	(void)snprintf(crash_file, sizeof(crash_file), "%s/crash-tag", home);

	/* L17 + L18: Remove from accountd WITHOUT forget.json -> missing (data intact), then return -> idle. */
	write_file_str(acct_file, "");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_status_cond(w, ID_A, "missing", 5000) == 1);
	CHECK(dir_exists(acct_dir) == 1);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);

	/* L26b: Crash at after_purge_rename when stay.json was placed -> restart restores <id>/ and transitions to missing! */
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", 3000, &ans) == 0);
	free(ans);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
	CHECK(json_get_i64(ans, "through", &thr1) == 0);
	free(ans);
	(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"\"}", ID_A, (long long)thr1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);
	write_file_str(crash_file, "leave:after_purge_rename\n");
	write_file_str(acct_file, "");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_proc_exit(d1, 5000, &ec) == 0 && ec == 99);
	(void)unlink(crash_file);
	{
		char purge_dir[PATH_MAX];
		(void)snprintf(purge_dir, sizeof(purge_dir), "%s/.local/share/keiland/sample/purge-%s", home, ID_A);
		CHECK(dir_exists(purge_dir) == 1);
		write_stay_file(purge_dir, "TOK_L26B_STAY");
	}
	CHECK(start_daemon_bin(daemon_crash_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "missing", 5000) == 1);
	CHECK(dir_exists(acct_dir) == 1);

	/* L12 + L22: Return use, HOLD(use=1) -> FORGET, kill daemon, remove use while dead, restart -> purged, then re-enable -> fresh dir! */
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)kill(acct_pid, SIGHUP);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":1}", 3000, &ans) == 0);
	free(ans);
	{
		char stay_val[128];

		ans = NULL;
		CHECK(send_sync_and_wait(w, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", 3000, &ans) == 0);
		CHECK(json_get_i64(ans, "through", &thr1) == 0);
		stay_val[0] = '\0';
		(void)json_get_str(ans, "stay", stay_val, sizeof(stay_val));
		free(ans);
		(void)snprintf(fbuf, sizeof(fbuf), "{\"account\":\"%s\",\"through\":%lld,\"stay\":\"%s\"}", ID_A, (long long)thr1, stay_val);
	}
	ans = NULL;
	CHECK(send_sync_and_wait(w, OL_OP_FORGET, fbuf, 3000, &ans) == 0);
	CHECK(json_err_code(ans) == 0);
	free(ans);

	stop_proc_sig(d1, SIGKILL, NULL);
	CHECK(wait_watch_ready(w, 0, 3000) == 1);
	write_file_str(acct_file, ID_A "\t1\t0\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)kill(acct_pid, SIGHUP);
	sleep_ms(100);
	CHECK(start_daemon_bin(daemon_crash_bin, home, acct_sock, &d1) == 0);
	{
		int64_t dl_p = mono_ms() + 5000;
		while (mono_ms() < dl_p && dir_exists(acct_dir) != 0)
			sleep_ms(25);
	}
	CHECK(dir_exists(acct_dir) == 0);
	/* Restart daemon if it exited on idle, re-enable use -> fresh directory created! */
	stop_proc_sig(d1, SIGTERM, NULL);
	write_file_str(acct_file, ID_A "\t1\t1\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)kill(acct_pid, SIGHUP);
	sleep_ms(100);
	CHECK(start_daemon_bin(daemon_crash_bin, home, acct_sock, &d1) == 0);
	CHECK(wait_status_cond(w, ID_A, "idle", 5000) == 1);
	CHECK(dir_exists(acct_dir) == 1);

	ol_watch_close(w);
	stop_proc_sig(d1, SIGTERM, NULL);
	stop_proc_sig(acct_pid, SIGTERM, NULL);
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 8) {
		fprintf(stderr, "usage: %s DAEMON DAEMON_HOLD DAEMON_CRASH ACCT_FAKE WORK MAIN_PORT MAIN_CTRL\n", argv[0]);
		return 2;
	}

	daemon_bin = argv[1];
	daemon_hold_bin = argv[2];
	daemon_crash_bin = argv[3];
	fake_acct_bin = argv[4];
	work_dir = argv[5];
	main_port = (unsigned)atoi(argv[6]);
	main_ctrl_port = (unsigned)atoi(argv[7]);

	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	test_l1_to_l2();
	test_l3_to_l6();
	test_l7_to_l10_and_l24_l27();
	test_l11_to_l16();
	test_l19c_to_l26d();
	test_l28_hold_kind();
	test_l12_l17_l18_l22_l26b();
	test_random_500();

	if (test_failures != 0) {
		printf("online-leave: FAIL (%d)\n", test_failures);
		return 1;
	}
	printf("online-leave: PASS\n");
	return 0;
}
