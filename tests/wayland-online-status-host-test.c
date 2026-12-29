/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the online account uses field in accounts-zedbsd.c against
 * accountd-fake, and of kl_backend_online_status_* in online-zedbsd.c against
 * a minimal ol_control_server stand-in: status summaries, pause/resume
 * replies, disconnect and reconnect, and clean shutdown under sanitizers.
 *
 * Built and run by tests/wayland-online-status-host-test.sh.
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/desktop/libonline/control.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define TEST_WAIT_MS	10000U

static unsigned test_checks;
static unsigned test_failures;

static void check(int ok, const char *what);
static uint64_t now_ms(void);

/*
 * Fake control socket server state shared between main test and server thread.
 */
static struct {
	pthread_mutex_t lock;
	pthread_t thread;
	int running;
	int stop;
	char sock_path[256];
	char *status_json;
	size_t status_len;
	int pause_reply_error;
	unsigned saw_pause;
	unsigned saw_resume;
	unsigned status_dirty;
	int ready;
} srv;

/* Formats a status JSON string for the fake cloud daemon. */
static void
srv_set_status(
	const struct ol_status_account *accounts,
	size_t count)
{
	char *json;
	size_t len;

	json = NULL;
	len = 0U;
	if (ol_status_to_json("cloud", accounts, count, &json, &len) != 0)
		return;

	(void)pthread_mutex_lock(&srv.lock);
	free(srv.status_json);
	srv.status_json = json;
	srv.status_len = len;
	srv.status_dirty = 1U;
	(void)pthread_mutex_unlock(&srv.lock);
}

/* Server thread driving ol_control_server until srv.stop becomes 1. */
static void *
srv_thread_fn(
	void *arg)
{
	struct ol_control_server *server;
	struct pollfd pfds[64];
	struct ol_control_request req;
	char *status_copy;
	size_t status_len;
	size_t nfds;
	int stop_now;
	int dirty;
	int pause_err;
	int error;

	(void)arg;
	server = NULL;
	error = ol_control_server_open(srv.sock_path, "cloud", &server);
	if (error != 0)
		return NULL;

	(void)pthread_mutex_lock(&srv.lock);
	srv.ready = 1;
	(void)pthread_mutex_unlock(&srv.lock);

	for (;;) {
		(void)pthread_mutex_lock(&srv.lock);
		stop_now = srv.stop;
		dirty = (int)srv.status_dirty;
		srv.status_dirty = 0U;
		status_len = srv.status_len;
		status_copy = NULL;
		if (srv.status_json != NULL) {
			status_copy = malloc(status_len + 1U);
			if (status_copy != NULL)
				memcpy(status_copy, srv.status_json, status_len + 1U);
		}
		(void)pthread_mutex_unlock(&srv.lock);

		if (stop_now != 0) {
			free(status_copy);
			break;
		}
		if (dirty != 0)
			ol_control_server_notify_status(server);

		nfds = ol_control_server_fill_poll(server, pfds, 64U);
		if (nfds > 0U)
			(void)poll(pfds, (nfds_t)nfds, 20);
		else
			(void)usleep(20000U);

		(void)ol_control_server_step(server, pfds, nfds, (int64_t)now_ms(), status_copy, status_len);
		while (ol_control_server_take(server, &req) != 0) {
			if (req.op == OL_OP_PAUSE) {
				(void)pthread_mutex_lock(&srv.lock);
				srv.saw_pause++;
				pause_err = srv.pause_reply_error;
				(void)pthread_mutex_unlock(&srv.lock);
				(void)ol_control_server_reply_error(server, req.client_id, req.request, pause_err);
			} else if (req.op == OL_OP_RESUME) {
				(void)pthread_mutex_lock(&srv.lock);
				srv.saw_resume++;
				pause_err = srv.pause_reply_error;
				(void)pthread_mutex_unlock(&srv.lock);
				(void)ol_control_server_reply_error(server, req.client_id, req.request, pause_err);
			} else {
				(void)ol_control_server_reply_error(server, req.client_id, req.request, ENOTSUP);
			}
			free(req.json);
		}
		(void)ol_control_server_flush_watches(server, (int64_t)now_ms(), status_copy, status_len);
		free(status_copy);
	}

	ol_control_server_close(server);
	return NULL;
}

static void
srv_start(
	const char *sock_path)
{
	(void)pthread_mutex_lock(&srv.lock);
	srv.stop = 0;
	srv.ready = 0;
	(void)snprintf(srv.sock_path, sizeof(srv.sock_path), "%s", sock_path);
	(void)pthread_mutex_unlock(&srv.lock);

	check(pthread_create(&srv.thread, NULL, srv_thread_fn, NULL) == 0, "fake control server thread starts");
	srv.running = 1;

	while (1) {
		int is_ready;

		(void)pthread_mutex_lock(&srv.lock);
		is_ready = srv.ready;
		(void)pthread_mutex_unlock(&srv.lock);
		if (is_ready != 0)
			break;
		(void)usleep(5000U);
	}
}

static void
srv_stop(void)
{
	if (srv.running == 0)
		return;
	(void)pthread_mutex_lock(&srv.lock);
	srv.stop = 1;
	(void)pthread_mutex_unlock(&srv.lock);
	(void)pthread_join(srv.thread, NULL);
	srv.running = 0;
}

static void
check(
	int ok,
	const char *what)
{
	test_checks++;
	if (ok)
		return;
	test_failures++;
	printf("FAIL: %s\n", what);
}

static uint64_t
now_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int
wait_status(
	struct kl_backend_online_status_watch *watch,
	struct kl_backend_online_status *out,
	unsigned want_running,
	unsigned want_accounts,
	unsigned want_busy,
	unsigned want_attention,
	unsigned want_paused)
{
	uint64_t deadline;
	unsigned changed;

	deadline = now_ms() + TEST_WAIT_MS;
	for (;;) {
		changed = 0U;
		(void)kl_backend_online_status_update(watch, &changed);
		if (kl_backend_online_status_get(watch, KL_BACKEND_ONLINE_CLOUD, out) == 0) {
			if (out->running == want_running &&
			    out->accounts == want_accounts &&
			    out->busy == want_busy &&
			    out->attention == want_attention &&
			    out->paused == want_paused)
				return 1;
		}
		if (now_ms() >= deadline)
			return 0;
		(void)usleep(10000U);
	}
}

static void
test_accounts_uses(
	const char *daemon_prog,
	const char *dir)
{
	struct kl_backend_online_accounts *accounts;
	struct kl_backend_online_account list[KL_BACKEND_ACCOUNTS_MAX];
	char file_path[512];
	FILE *f;
	pid_t child;
	uint64_t deadline;
	unsigned changed;
	size_t count;
	int status;

	(void)snprintf(file_path, sizeof(file_path), "%s/accounts.txt", dir);
	f = fopen(file_path, "w");
	check(f != NULL, "accounts file opens");
	if (f == NULL)
		return;
	(void)fprintf(f, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\t1\t%u\t0\ta@example.org\tA\ttok\t3600\n", KL_ONLINE_USE_MAIL | KL_ONLINE_USE_STORAGE);
	(void)fprintf(f, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\t2\t%u\t2\tb@example.org\tB\ttok\t3600\n", KL_ONLINE_USE_CALENDAR);
	(void)fclose(f);

	child = fork();
	if (child == 0) {
		execl(daemon_prog, daemon_prog, "-s", ACCOUNTS_SOCKET_PATH, "-f", file_path, (char *)NULL);
		_exit(127);
	}
	check(child > 0, "accountd-fake starts");

	accounts = kl_backend_online_accounts_open();
	check(accounts != NULL, "accounts backend opens");
	count = 0U;
	deadline = now_ms() + TEST_WAIT_MS;
	while (now_ms() < deadline) {
		changed = 0U;
		(void)kl_backend_online_accounts_update(accounts, &changed);
		if (changed != 0U) {
			count = kl_backend_online_accounts_get(accounts, list, KL_BACKEND_ACCOUNTS_MAX);
			if (count == 2U)
				break;
		}
		(void)usleep(10000U);
	}

	check(count == 2U, "two accounts read from accountd-fake");
	if (count == 2U) {
		check(list[0].uses == (KL_ONLINE_USE_MAIL | KL_ONLINE_USE_STORAGE), "first account has mail and storage uses");
		check(list[0].sign_in == 0, "first account is signed in");
		check(list[1].uses == KL_ONLINE_USE_CALENDAR, "second account has calendar use");
		check(list[1].sign_in == 1, "second account waits for sign in");
	}

	kl_backend_online_accounts_close(accounts);
	if (child > 0) {
		(void)kill(child, SIGTERM);
		(void)waitpid(child, &status, 0);
	}
}

static void
test_online_status(
	const char *home_dir)
{
	struct kl_backend_online_status_watch *watch;
	struct kl_backend_online_status st;
	struct ol_status_account accts[4];
	char dir_path[256];
	char sock_path[512];
	uint64_t deadline;
	unsigned changed;
	int pause_err;
	int got;

	(void)snprintf(dir_path, sizeof(dir_path), "%s/.local/share/keiland/cloud", home_dir);
	(void)snprintf(sock_path, sizeof(sock_path), "%s/control.sock", dir_path);
	(void)unlink(sock_path);

	watch = kl_backend_online_status_open();
	check(watch != NULL, "online status watcher opens");
	if (watch == NULL)
		return;

	/* Before daemon starts: running is 0. */
	memset(&st, 0, sizeof(st));
	check(kl_backend_online_status_get(watch, KL_BACKEND_ONLINE_CLOUD, &st) == 0, "get succeeds while disconnected");
	check(st.running == 0U, "running is 0 before daemon starts");
	check(kl_backend_online_status_get(watch, 99U, &st) == EINVAL, "invalid kind rejected");

	/* Start fake daemon with idle account. */
	memset(accts, 0, sizeof(accts));
	(void)snprintf(accts[0].id, sizeof(accts[0].id), "11111111111111111111111111111111");
	(void)snprintf(accts[0].phase, sizeof(accts[0].phase), "idle");
	accts[0].total = -1;
	srv_set_status(accts, 1U);
	srv_start(sock_path);

	check(wait_status(watch, &st, 1U, 1U, 0U, 0U, 0U), "status becomes running with 1 idle account");

	/* Transition to syncing + blocked + attention phases. */
	memset(accts, 0, sizeof(accts));
	(void)snprintf(accts[0].id, sizeof(accts[0].id), "11111111111111111111111111111111");
	(void)snprintf(accts[0].phase, sizeof(accts[0].phase), "syncing");
	accts[0].total = 12;
	accts[0].done = 5;
	accts[0].pending = 3U;
	(void)snprintf(accts[1].id, sizeof(accts[1].id), "22222222222222222222222222222222");
	(void)snprintf(accts[1].phase, sizeof(accts[1].phase), "sign_in");
	accts[1].blocked = 2U;
	accts[1].total = -1;
	(void)snprintf(accts[2].id, sizeof(accts[2].id), "33333333333333333333333333333333");
	(void)snprintf(accts[2].phase, sizeof(accts[2].phase), "full");
	accts[2].total = -1;
	(void)snprintf(accts[3].id, sizeof(accts[3].id), "44444444444444444444444444444444");
	(void)snprintf(accts[3].phase, sizeof(accts[3].phase), "broken");
	(void)snprintf(accts[3].error, sizeof(accts[3].error), "newer");
	accts[3].total = -1;
	srv_set_status(accts, 4U);

	check(wait_status(watch, &st, 1U, 4U, 1U, 3U, 0U), "summary counts busy and attention phases");
	check(st.items == 7U, "remaining syncing items computed");
	check(st.pending == 3U, "pending count summed");
	check(st.blocked == 2U, "blocked count summed");
	check(st.sign_in == 1U, "sign_in count tracked");
	check(st.full == 1U, "full count tracked");

	/* PAUSE succeeds and sets paused. */
	(void)pthread_mutex_lock(&srv.lock);
	srv.pause_reply_error = 0;
	(void)pthread_mutex_unlock(&srv.lock);
	check(kl_backend_online_status_pause(watch, 1U) == 0, "pause queued");

	memset(accts, 0, sizeof(accts));
	(void)snprintf(accts[0].id, sizeof(accts[0].id), "11111111111111111111111111111111");
	(void)snprintf(accts[0].phase, sizeof(accts[0].phase), "paused");
	accts[0].paused = 1;
	accts[0].total = -1;
	srv_set_status(accts, 1U);

	got = 0;
	pause_err = -1;
	deadline = now_ms() + TEST_WAIT_MS;
	while (now_ms() < deadline) {
		changed = 0U;
		(void)kl_backend_online_status_update(watch, &changed);
		if ((changed & KL_BACKEND_ONLINE_CHANGED_PAUSE) != 0U) {
			if (kl_backend_online_status_take_pause(watch, &pause_err) != 0) {
				got = 1;
				break;
			}
		}
		(void)usleep(10000U);
	}
	check(got != 0 && pause_err == 0, "pause reply received with error 0");
	check(wait_status(watch, &st, 1U, 1U, 0U, 0U, 1U), "paused becomes 1");

	/* RESUME failure is surfaced to caller. */
	(void)pthread_mutex_lock(&srv.lock);
	srv.pause_reply_error = EIO;
	(void)pthread_mutex_unlock(&srv.lock);
	check(kl_backend_online_status_pause(watch, 0U) == 0, "resume queued");

	got = 0;
	pause_err = 0;
	deadline = now_ms() + TEST_WAIT_MS;
	while (now_ms() < deadline) {
		changed = 0U;
		(void)kl_backend_online_status_update(watch, &changed);
		if (kl_backend_online_status_take_pause(watch, &pause_err) != 0) {
			got = 1;
			break;
		}
		(void)usleep(10000U);
	}
	check(got != 0 && pause_err == EIO, "failed resume reply carries EIO");

	/* Disconnect drops running to 0. */
	srv_stop();
	check(wait_status(watch, &st, 0U, 1U, 0U, 0U, 1U), "disconnect clears running while preserving snapshot");

	/* Reconnect restores running and delivers new status. */
	memset(accts, 0, sizeof(accts));
	(void)snprintf(accts[0].id, sizeof(accts[0].id), "11111111111111111111111111111111");
	(void)snprintf(accts[0].phase, sizeof(accts[0].phase), "offline");
	accts[0].total = -1;
	srv_set_status(accts, 1U);
	srv_start(sock_path);

	check(wait_status(watch, &st, 1U, 1U, 0U, 0U, 0U), "reconnect restores running");
	check(st.offline == 1U, "offline count updated after reconnect");

	srv_stop();
	kl_backend_online_status_close(watch);
	free(srv.status_json);
	srv.status_json = NULL;
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 3) {
		printf("usage: %s FAKE-DAEMON OUTDIR\n", argv[0]);
		return 2;
	}

	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	(void)pthread_mutex_init(&srv.lock, NULL);

	test_accounts_uses(argv[1], argv[2]);
	test_online_status(getenv("HOME"));

	(void)pthread_mutex_destroy(&srv.lock);
	printf("online-status: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}
