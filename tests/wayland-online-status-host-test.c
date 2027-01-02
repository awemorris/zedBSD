/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the online account uses field in accounts-zedbsd.c against
 * accountd-fake, and of kl_backend_online_status_* in online-zedbsd.c against
 * a minimal ol_control_server stand-in: status summaries, the accounts' work
 * and its sum, pause/resume replies, disconnect and reconnect, and clean
 * shutdown under sanitizers.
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
static void account_set(struct ol_status_account *account, char id, const char *phase);
static void account_batch(struct ol_status_account *account, int down, int64_t files, int64_t all, int percent);
static void account_list(struct ol_status_account *account, int64_t done, int64_t total, int first);
static int wait_work(struct kl_backend_online_status_watch *watch, struct kl_backend_online_status *out, const struct ol_status_account *accounts, size_t count);
static void test_online_work(struct kl_backend_online_status_watch *watch);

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

/* Makes one account of a phase, with no work; id is the letter its identifier repeats. */
static void
account_set(
	struct ol_status_account *account,
	char id,
	const char *phase)
{
	memset(account, 0, sizeof(*account));
	memset(account->id, id, 32U);
	(void)snprintf(account->phase, sizeof(account->phase), "%s", phase);
	account->total = -1;
	ol_work_clear(&account->work);
}

/* Gives an account changes being sent (down 0) or files being fetched (down 1). */
static void
account_batch(
	struct ol_status_account *account,
	int down,
	int64_t files,
	int64_t all,
	int percent)
{
	if (down != 0) {
		account->work.down_files = files;
		account->work.down_all = all;
		account->work.down_percent = percent;
	} else {
		account->work.up_files = files;
		account->work.up_all = all;
		account->work.up_percent = percent;
	}

	account->work.percent = percent;
}

/* Gives an account a whole list under way. */
static void
account_list(
	struct ol_status_account *account,
	int64_t done,
	int64_t total,
	int first)
{
	account->work.listing = 1;
	account->work.list_done = done;
	account->work.list_total = total;
	account->work.first = first;
}

/*
 * Publishes the accounts and waits until the watcher has the same number of
 * them with the same phase, work and time of the first one.  Returns 1 with
 * the summary in *out.
 */
static int
wait_work(
	struct kl_backend_online_status_watch *watch,
	struct kl_backend_online_status *out,
	const struct ol_status_account *accounts,
	size_t count)
{
	struct kl_backend_online_account_info infos[8];
	uint64_t deadline;
	unsigned changed;
	size_t got;
	size_t i;
	int same;

	srv_set_status(accounts, count);
	deadline = now_ms() + TEST_WAIT_MS;
	for (;;) {
		changed = 0U;
		(void)kl_backend_online_status_update(watch, &changed);
		got = kl_backend_online_status_accounts(watch, infos, 8U);
		same = got == count;
		for (i = 0U; same != 0 && i < count; i++) {
			if (strcmp(infos[i].id, accounts[i].id) != 0 ||
			    strcmp(infos[i].phase, accounts[i].phase) != 0 ||
			    strcmp(infos[i].error, accounts[i].error) != 0 ||
			    infos[i].last != accounts[i].last ||
			    infos[i].paused != accounts[i].paused ||
			    infos[i].work.up_all != accounts[i].work.up_all ||
			    infos[i].work.down_all != accounts[i].work.down_all ||
			    infos[i].work.list_done != accounts[i].work.list_done ||
			    infos[i].work.list_total != accounts[i].work.list_total)
				same = 0;
		}

		if (same != 0 && kl_backend_online_status_get(watch, KL_BACKEND_ONLINE_CLOUD, out) == 0)
			return 1;
		if (now_ms() >= deadline)
			return 0;
		(void)usleep(10000U);
	}
}

/*
 * What the accounts do: which count as working, the sums of their counts, a
 * percent only while one works, and those that retry or prepare.
 */
static void
test_online_work(
	struct kl_backend_online_status_watch *watch)
{
	struct kl_backend_online_account_info infos[4];
	struct kl_backend_online_status st;
	struct ol_status_account accts[4];
	size_t count;

	/* One account sending while its phase is idle. */
	account_set(&accts[0], '1', "idle");
	accts[0].last = 100;
	account_batch(&accts[0], 0, 3, 12, 45);
	check(wait_work(watch, &st, accts, 1U), "a sending account arrives");
	check(st.busy == 1U && st.working == 1U, "an idle account that sends is busy and working");
	check(st.work.up_files == 3 && st.work.up_all == 12, "the files sent are counted");
	check(st.work.up_percent == 45 && st.work.percent == 45, "one account's percent is the percent");
	check(st.work.down_all == 0 && st.work.down_percent == -1, "nothing is fetched");
	check(st.work.listing == 0U && st.work.list_total == -1 && st.work.list_percent == -1, "nothing is listed");
	check(st.retrying == 0U && st.preparing == 0U, "a sending account neither retries nor prepares");
	count = kl_backend_online_status_accounts(watch, infos, 4U);
	check(count == 1U && infos[0].work.up_files == 3 && infos[0].work.up_all == 12 && infos[0].work.up_percent == 45, "the account's own work is kept");

	/* Two accounts at work: the counts are summed and no percent is said. */
	account_set(&accts[0], '1', "idle");
	account_batch(&accts[0], 0, 3, 12, 45);
	account_set(&accts[1], '2', "waiting");
	account_batch(&accts[1], 0, 1, 4, 20);
	account_batch(&accts[1], 1, 2, 8, 30);
	check(wait_work(watch, &st, accts, 2U), "two working accounts arrive");
	check(st.busy == 2U && st.working == 2U, "both accounts work");
	check(st.work.up_files == 4 && st.work.up_all == 16, "the files sent are summed");
	check(st.work.down_files == 2 && st.work.down_all == 8, "the files fetched are summed");
	check(st.work.up_percent == -1 && st.work.down_percent == -1 && st.work.percent == -1 && st.work.list_percent == -1, "two accounts have no percent");

	/* A stopped or offline account's changes are not under way. */
	account_set(&accts[0], '1', "paused");
	accts[0].paused = 1;
	account_batch(&accts[0], 0, 1, 5, 10);
	account_set(&accts[1], '2', "offline");
	account_batch(&accts[1], 0, 2, 6, 10);
	account_set(&accts[2], '3', "syncing");
	accts[2].paused = 1;
	account_batch(&accts[2], 1, 1, 7, 10);
	account_list(&accts[2], 10, 20, 0);
	check(wait_work(watch, &st, accts, 3U), "stopped accounts arrive");
	check(st.busy == 0U && st.working == 0U, "no stopped or offline account is busy");
	check(st.work.up_all == 0 && st.work.down_all == 0 && st.work.listing == 0U, "their work is not summed");

	/* The service did not answer. */
	account_set(&accts[0], '1', "waiting");
	(void)snprintf(accts[0].error, sizeof(accts[0].error), "service");
	account_list(&accts[0], 120500, -1, 1);
	check(wait_work(watch, &st, accts, 1U), "a retrying account arrives");
	check(st.retrying == 1U && st.preparing == 0U, "a waiting account with a service error retries");
	check(st.busy == 0U && st.working == 0U && st.work.listing == 0U, "a list that waits is not under way");
	count = kl_backend_online_status_accounts(watch, infos, 4U);
	check(count == 1U && infos[0].work.listing == 1U && infos[0].work.first == 1U && infos[0].work.list_done == 120500, "the waiting account keeps its list");

	/* Changes that wait for an answer of the service are not under way: no count of them is said. */
	account_set(&accts[0], '1', "waiting");
	(void)snprintf(accts[0].error, sizeof(accts[0].error), "service");
	accts[0].last = 100;
	account_batch(&accts[0], 0, 0, 12, 0);
	check(wait_work(watch, &st, accts, 1U), "a retrying account with changes arrives");
	check(st.retrying == 1U && st.busy == 0U && st.working == 0U && st.work.up_all == 0, "the changes of an unanswered account are not under way");

	/* An account that never finished a round and has no trouble prepares. */
	account_set(&accts[0], '1', "waiting");
	check(wait_work(watch, &st, accts, 1U), "a new account arrives");
	check(st.preparing == 1U && st.retrying == 0U && st.busy == 0U, "a new waiting account prepares");

	account_set(&accts[0], '1', "syncing");
	check(wait_work(watch, &st, accts, 1U), "a first round arrives");
	check(st.preparing == 1U && st.busy == 1U && st.working == 0U, "a first round without a list is busy, not working");

	/* A first list, whose whole is unknown. */
	account_set(&accts[0], '1', "syncing");
	account_list(&accts[0], 120500, -1, 1);
	check(wait_work(watch, &st, accts, 1U), "a first list arrives");
	check(st.working == 1U && st.busy == 1U, "a listing account works");
	check(st.work.listing == 1U && st.work.first == 1U && st.work.list_done == 120500, "the items listed are counted");
	check(st.work.list_total == -1 && st.work.list_percent == -1, "a first list has no whole");

	/* A list of which the last whole is known. */
	account_set(&accts[0], '1', "syncing");
	accts[0].last = 100;
	account_list(&accts[0], 120500, 249300, 0);
	check(wait_work(watch, &st, accts, 1U), "a second list arrives");
	check(st.work.list_total == 249300 && st.work.list_percent == 48 && st.work.first == 0U, "the list has its percent");
	check(st.preparing == 0U, "an account that finished once does not prepare");
	count = kl_backend_online_status_accounts(watch, infos, 4U);
	check(count == 1U && infos[0].work.list_percent == 48, "the account has its list percent");

	/* Two lists, one without a whole. */
	account_set(&accts[0], '1', "syncing");
	account_list(&accts[0], 100, 400, 0);
	account_set(&accts[1], '2', "syncing");
	account_list(&accts[1], 50, -1, 1);
	check(wait_work(watch, &st, accts, 2U), "two lists arrive");
	check(st.work.list_done == 150 && st.work.list_total == -1 && st.work.list_percent == -1, "one unknown whole leaves the sum unknown");
	check(st.work.first == 1U && st.working == 2U, "a first list among them is said");

	account_set(&accts[0], '1', "syncing");
	account_list(&accts[0], 100, 400, 0);
	account_set(&accts[1], '2', "syncing");
	account_list(&accts[1], 50, 200, 0);
	check(wait_work(watch, &st, accts, 2U), "two lists of known wholes arrive");
	check(st.work.list_done == 150 && st.work.list_total == 600 && st.work.list_percent == -1, "two wholes are summed without a percent");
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
	check(st.working == 0U && st.work.up_all == 0 && st.work.up_files == 0 && st.work.down_all == 0, "bytes sent are not counted as files");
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

	/* The accounts' work and its sum. */
	test_online_work(watch);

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
