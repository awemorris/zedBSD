/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of userland/desktop/wayland/online-daemons.c:
 * default daemon table, session/greeter/--testing guards, unreadable account
 * list handling with background key and held files, missing executable
 * throttling, SIGTERM/SIGKILL escalation, exit 0/75/76/signal restart delays,
 * burst backoff past 4 failures per minute without permanent stop, and
 * re-enabling before a stopped child exits.
 *
 * Built and run by tests/wayland-online-daemons-host-test.sh.
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/role.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/desktop/paths.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define TEST_SPAWNS_MAX		64U
#define TEST_SIGNALS_MAX	64U

static unsigned test_checks;
static unsigned test_failures;

static uint64_t fake_now_ms;
static uint64_t last_timer_due = UINT64_MAX;
static int key_mail_bg;
static int key_cal_bg;
static int key_cloud_bg;

static struct {
	char cmd[512];
	pid_t pid;
} fake_spawns[TEST_SPAWNS_MAX];
static unsigned fake_spawn_count;
static pid_t next_fake_pid = 10000;
static int fake_spawn_error;

static struct {
	pid_t pid;
	int sig;
} fake_signals[TEST_SIGNALS_MAX];
static unsigned fake_signal_count;

/* Real kill for helper child setup. */
int __real_kill(pid_t pid, int sig);

/* Intercepts kill() calls from online-daemons.c for fake PIDs. */
int
__wrap_kill(
	pid_t pid,
	int sig)
{
	if (pid >= 10000) {
		if (fake_signal_count < TEST_SIGNALS_MAX) {
			fake_signals[fake_signal_count].pid = pid;
			fake_signals[fake_signal_count].sig = sig;
			fake_signal_count++;
		}
		return 0;
	}
	return __real_kill(pid, sig);
}

/* Fake monotonic clock for online-daemons.c. */
uint64_t
kwl_milliseconds(
	void)
{
	return fake_now_ms;
}

/* Records timer wakeup requests from online-daemons.c. */
void
kwl_timer_wake_at(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;
	last_timer_due = at_ms;
}

/* Provides fake settings numbers for background keys. */
int
kwl_settings_number(
	struct kwl_server *server,
	const char *name,
	int *number)
{
	(void)server;
	if (name == NULL || number == NULL)
		return ENOENT;
	if (strcmp(name, "test.mail.bg") == 0) {
		*number = key_mail_bg;
		return 0;
	}
	if (strcmp(name, "test.cal.bg") == 0) {
		*number = key_cal_bg;
		return 0;
	}
	if (strcmp(name, "test.cloud.bg") == 0) {
		*number = key_cloud_bg;
		return 0;
	}
	return ENOENT;
}

/* Synchronous fake kwl_spawn assigning deterministic PIDs. */
int
kwl_spawn(
	struct kwl_server *server,
	const char *command,
	kwl_spawn_fn *then,
	void *context)
{
	pid_t pid;

	if (fake_spawn_error != 0)
		return fake_spawn_error;

	pid = next_fake_pid++;
	if (fake_spawn_count < TEST_SPAWNS_MAX) {
		(void)snprintf(fake_spawns[fake_spawn_count].cmd, sizeof(fake_spawns[0].cmd), "%s", command);
		fake_spawns[fake_spawn_count].pid = pid;
		fake_spawn_count++;
	}
	if (then != NULL)
		then(server, pid, 0, context);
	return 0;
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

static void
reset_events(void)
{
	fake_spawn_count = 0U;
	fake_signal_count = 0U;
}

static int
make_exec_file(
	const char *path)
{
	int fd;

	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0700);
	if (fd < 0)
		return -1;
	(void)close(fd);
	return 0;
}

static int
make_empty_file(
	const char *path)
{
	int fd;

	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return -1;
	(void)close(fd);
	return 0;
}

/* Obtains real waitpid status integers via short-lived helper children. */
static int
status_exit(
	int code)
{
	pid_t pid;
	int status;

	pid = fork();
	if (pid == 0)
		_exit(code);
	status = 0;
	(void)waitpid(pid, &status, 0);
	return status;
}

static int
status_signal(void)
{
	pid_t pid;
	int status;

	pid = fork();
	if (pid == 0) {
		for (;;)
			(void)pause();
	}
	(void)__real_kill(pid, SIGKILL);
	status = 0;
	(void)waitpid(pid, &status, 0);
	return status;
}

static void
make_account(
	struct kl_backend_online_account *acct,
	const char *id,
	unsigned uses)
{
	memset(acct, 0, sizeof(*acct));
	(void)snprintf(acct->id, sizeof(acct->id), "%s", id);
	(void)snprintf(acct->address, sizeof(acct->address), "user@example.org");
	acct->uses = uses;
}

int
main(
	int argc,
	char **argv)
{
	struct kwl_online_daemon_spec specs[3];
	struct kwl_server *server;
	struct kl_backend_online_account accts[3];
	char home_dir[256];
	char prog_mail[300];
	char prog_cal[300];
	char prog_cloud[300];
	char held_dir[300];
	char held_file[320];
	int st_0;
	int st_75;
	int st_76;
	int st_err;
	int st_sig;
	pid_t cloud_pid;
	pid_t mail_pid;
	unsigned i;

	if (argc != 2) {
		printf("usage: %s OUTDIR\n", argv[0]);
		return 2;
	}

	server = calloc(1U, sizeof(*server));
	if (server == NULL)
		return 1;

	st_0 = status_exit(0);
	st_75 = status_exit(75);
	st_76 = status_exit(76);
	st_err = status_exit(1);
	st_sig = status_signal();

	(void)snprintf(home_dir, sizeof(home_dir), "%s/home", argv[1]);
	(void)mkdir(home_dir, 0700);
	(void)setenv("HOME", home_dir, 1);

	(void)snprintf(prog_mail, sizeof(prog_mail), "%s/mailsync", argv[1]);
	(void)snprintf(prog_cal, sizeof(prog_cal), "%s/calendarsync", argv[1]);
	(void)snprintf(prog_cloud, sizeof(prog_cloud), "%s/cloudsync", argv[1]);
	(void)unlink(prog_mail);
	(void)unlink(prog_cal);
	(void)unlink(prog_cloud);

	/* 1. Default table uses libexec paths and starts nothing while greeter/--testing/no-session. */
	server->session = 1;
	server->greeter = 1;
	server->role = KWL_ROLE_NORMAL;
	make_account(&accts[0], "11111111111111111111111111111111", KL_ONLINE_USE_STORAGE);
	kwl_online_daemons_accounts(server, accts, 1U);
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "greeter starts no sync daemon");

	server->greeter = 0;
	server->role = KWL_ROLE_TESTING;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "--testing starts no sync daemon");

	server->role = KWL_ROLE_NORMAL;
	server->session = 0;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "non-session starts no sync daemon");
	kwl_online_daemons_close(server);

	/* 2. Custom specs with background keys: unreadable accountd still starts key=1 and held. */
	specs[0].use = KL_ONLINE_USE_MAIL;
	specs[0].kind = "mail";
	specs[0].program = prog_mail;
	specs[0].key = "test.mail.bg";
	specs[1].use = KL_ONLINE_USE_CALENDAR;
	specs[1].kind = "calendar";
	specs[1].program = prog_cal;
	specs[1].key = "test.cal.bg";
	specs[2].use = KL_ONLINE_USE_STORAGE;
	specs[2].kind = "cloud";
	specs[2].program = prog_cloud;
	specs[2].key = "test.cloud.bg";

	check(make_exec_file(prog_mail) == 0, "mailsync fake binary created");
	check(make_exec_file(prog_cal) == 0, "calendarsync fake binary created");

	kwl_online_daemons_set_specs(specs, 3U);
	server->session = 1;
	server->greeter = 0;
	server->role = KWL_ROLE_NORMAL;
	fake_now_ms = 1000ULL;
	key_mail_bg = 1;
	key_cal_bg = 0;
	key_cloud_bg = 0;

	/* accountd unreadable (accounts_known == 0): key=1 starts mail even without accountd. */
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U, "key=1 starts mailsync while accountd is absent");
	check(strstr(fake_spawns[0].cmd, prog_mail) != NULL, "spawned mailsync command");
	mail_pid = fake_spawns[0].pid;

	/* Drop key_mail_bg to 0 while accountd is STILL unreadable: running daemon must NOT be stopped. */
	key_mail_bg = 0;
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_signal_count == 0U, "running daemon is not stopped while account list is unreadable");

	/* held file for calendar starts calendarsync even while accountd is absent. */
	(void)snprintf(held_dir, sizeof(held_dir), "%s/.local", home_dir);
	(void)mkdir(held_dir, 0700);
	(void)snprintf(held_dir, sizeof(held_dir), "%s/.local/share", home_dir);
	(void)mkdir(held_dir, 0700);
	(void)snprintf(held_dir, sizeof(held_dir), "%s/.local/share/keiland", home_dir);
	(void)mkdir(held_dir, 0700);
	(void)snprintf(held_dir, sizeof(held_dir), "%s/.local/share/keiland/calendar", home_dir);
	(void)mkdir(held_dir, 0700);
	(void)snprintf(held_file, sizeof(held_file), "%s/held", held_dir);
	check(make_empty_file(held_file) == 0, "calendar held marker created");

	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U && strstr(fake_spawns[0].cmd, prog_cal) != NULL, "held marker starts calendarsync without accountd");

	/* 3. Account list becomes readable (empty): mailsync stops, calendarsync stays (held). */
	reset_events();
	kwl_online_daemons_accounts(server, accts, 0U);
	kwl_online_daemons_tick(server);
	check(fake_signal_count == 1U && fake_signals[0].pid == mail_pid && fake_signals[0].sig == SIGTERM, "unneeded mailsync receives SIGTERM once list is readable");

	/* Tick again before 10 s: no duplicate SIGTERM, no SIGKILL yet. */
	fake_now_ms += 9000ULL;
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_signal_count == 0U, "no duplicate SIGTERM or early SIGKILL before 10 s");

	/* At +10 s: SIGKILL is sent. */
	fake_now_ms += 1000ULL;
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_signal_count == 1U && fake_signals[0].pid == mail_pid && fake_signals[0].sig == SIGKILL, "SIGKILL sent after 10 s grace");

	/* Re-enable mail use BEFORE mailsync exits: on exit, must restart immediately without counting backoff! */
	make_account(&accts[0], "11111111111111111111111111111111", KL_ONLINE_USE_MAIL);
	kwl_online_daemons_accounts(server, accts, 1U);
	reset_events();
	check(kwl_online_daemons_child_ended(server, (long)mail_pid, st_sig) == 1, "stopped child end recognized");
	check(fake_spawn_count == 1U && strstr(fake_spawns[0].cmd, prog_mail) != NULL, "re-enabled before exit restarts immediately");
	mail_pid = fake_spawns[0].pid;

	/* Unrelated PID returns 0. */
	check(kwl_online_daemons_child_ended(server, 99999L, st_0) == 0, "unrelated child PID returns 0");

	/* 4. Missing cloudsync executable: logged once, does not keep probing until account list changes. */
	make_account(&accts[1], "22222222222222222222222222222222", KL_ONLINE_USE_STORAGE);
	kwl_online_daemons_accounts(server, accts, 2U);
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "missing cloudsync is not spawned");

	/* Install cloudsync while list hasn't changed -> still not probed; changing list triggers start! */
	check(make_exec_file(prog_cloud) == 0, "cloudsync fake binary created");
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "missing executable stays dormant until account list changes");

	make_account(&accts[1], "33333333333333333333333333333333", KL_ONLINE_USE_STORAGE);
	kwl_online_daemons_accounts(server, accts, 2U);
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U && strstr(fake_spawns[0].cmd, prog_cloud) != NULL, "changed account list probes and starts newly installed cloudsync");
	cloud_pid = fake_spawns[0].pid;

	/* 5. Exit 0 while NOT wanted -> stays stopped; exit 0 while STILL wanted -> restarts after 60 s. */
	(void)unlink(held_file);
	kwl_online_daemons_accounts(server, accts, 1U); /* drop cloud account */
	reset_events();
	check(kwl_online_daemons_child_ended(server, (long)cloud_pid, st_0) == 1, "cloud exit 0 handled");
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "exit 0 when no longer wanted stays stopped");

	/* Re-enable cloud, start it, then exit 0 while still wanted -> 60 s delay. */
	kwl_online_daemons_accounts(server, accts, 2U);
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U, "cloud starts again");
	cloud_pid = fake_spawns[0].pid;

	reset_events();
	check(kwl_online_daemons_child_ended(server, (long)cloud_pid, st_0) == 1, "cloud exit 0 while still wanted handled");
	fake_now_ms += 59999ULL;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "exit 0 while wanted waits full 60 s");
	fake_now_ms += 1ULL;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U, "exit 0 while wanted restarts at 60 s");
	cloud_pid = fake_spawns[0].pid;

	/* 6. Exit 75 waits 60 s and does NOT count toward crash burst. */
	for (i = 0U; i < 5U; i++) {
		reset_events();
		check(kwl_online_daemons_child_ended(server, (long)cloud_pid, st_75) == 1, "exit 75 handled");
		fake_now_ms += 59999ULL;
		kwl_online_daemons_tick(server);
		check(fake_spawn_count == 0U, "exit 75 does not restart before 60 s");
		fake_now_ms += 1ULL;
		kwl_online_daemons_tick(server);
		check(fake_spawn_count == 1U, "exit 75 restarts at 60 s");
		cloud_pid = fake_spawns[0].pid;
	}

	/* 7. Exit 76 / error / signal waits 2 s; >4 failures in 1 min waits 10 min, never permanently stops. */
	for (i = 0U; i < 4U; i++) {
		int status_val;

		status_val = (i == 0U) ? st_76 : ((i == 1U) ? st_err : st_sig);
		reset_events();
		check(kwl_online_daemons_child_ended(server, (long)cloud_pid, status_val) == 1, "failure exit handled");
		fake_now_ms += 1999ULL;
		kwl_online_daemons_tick(server);
		check(fake_spawn_count == 0U, "failure waits full 2 s");
		fake_now_ms += 1ULL;
		kwl_online_daemons_tick(server);
		check(fake_spawn_count == 1U, "failure 1..4 restarts at 2 s");
		cloud_pid = fake_spawns[0].pid;
	}

	/* 5th failure within 1 minute triggers 10-minute (600000 ms) backoff. */
	reset_events();
	check(kwl_online_daemons_child_ended(server, (long)cloud_pid, st_76) == 1, "5th failure triggers burst backoff");
	fake_now_ms += 599999ULL;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "5th failure waits full 10 minutes");
	fake_now_ms += 1ULL;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U, "restarts after 10-minute backoff (not limited)");

	/* 8. After account list becomes unreadable while running, key=0 or empty list never stops running daemons. */
	kwl_online_daemons_accounts(server, NULL, 0U);
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_signal_count == 0U, "accountd outage never stops running daemons");

	kwl_online_daemons_close(server);
	free(server);

	printf("online-daemons: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}
