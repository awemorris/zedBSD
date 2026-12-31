/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Launching and watching the per-kind online synchronization daemons
 * (mailsync, calendarsync, cloudsync) and the daemon of Remote Files
 * (remotefilesd).
 *
 * A daemon whose words the compositor has to believe (mailsync, for the
 * arrivals of mail) is started on a connection the compositor made, and
 * known by that connection's number; the others connect to the socket like
 * any program.  A daemon that loses its connection and does not end by
 * itself is stopped.
 *
 * Runs only in a normal user session (never on the login screen or under
 * --testing).  Each kind is wanted while at least one account enables its
 * use (once the account list is readable), its background settings key is
 * 1, or its local held marker exists under ~/.local/share/keiland/<kind>.
 * remotefilesd has no account: only its held marker starts it.
 * While the account list is unreadable, background keys and held markers
 * still start daemons, and no running daemon is stopped.  A held marker is
 * a file that no event tells of, so while a kind is not running a timer
 * has it looked for again every few seconds.
 */

#include "kwl.h"
#include "role.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Number of managed online daemon kinds. */
#define ONLINE_DAEMONS_MAX	4U

/* Grace period after SIGTERM before sending SIGKILL, in milliseconds. */
#define ONLINE_STOP_KILL_MS	10000ULL

/* How long a daemon whose connection went may take to end by itself. */
#define ONLINE_LOST_MS		10000ULL

/* Restart delays in milliseconds for exit 0/75, failures, and burst backoff. */
#define ONLINE_WAIT_IDLE_MS	60000ULL
#define ONLINE_WAIT_CRASH_MS	2000ULL
#define ONLINE_WAIT_BURST_MS	600000ULL
#define ONLINE_BURST_WINDOW_MS	60000ULL
#define ONLINE_BURST_LIMIT	4U

/* How long a held marker or a key may go unseen while a kind is not running. */
#define ONLINE_LOOK_MS		4000ULL

/* Runtime state tracked for one managed daemon kind. */
struct online_daemon_state {
	const struct kwl_online_daemon_spec *spec;
	pid_t pid;
	unsigned starting;
	unsigned stopping;
	unsigned sigkill_sent;
	unsigned missing_logged;
	uint64_t stop_sent_ms;
	uint64_t wait_until;
	uint64_t fail_at[ONLINE_BURST_LIMIT];
	unsigned fail_pos;
	unsigned fail_n;
	/* The number of the connection lent to it (0: none), and when it was first seen gone (0: not). */
	unsigned long long client;
	uint64_t lost_ms;
};

/*
 * Default table of managed sync daemons.
 *
 * The fourth field names the settings key that keeps the daemon running
 * without an account: the calendar's is on while an alarm of this computer's
 * events is to come; mail adds its own with its key.  The fifth is set for
 * the daemon started on a lent connection.  Use 0 is a daemon no account
 * starts.
 */
static const struct kwl_online_daemon_spec online_default_specs[ONLINE_DAEMONS_MAX] = {
	{ KL_ONLINE_USE_MAIL, "mail", KEILAND_LIBEXECDIR "/mailsync", NULL, 1U },
	{ KL_ONLINE_USE_CALENDAR, "calendar", KEILAND_LIBEXECDIR "/calendarsync", "calendar.background", 0U },
	{ KL_ONLINE_USE_STORAGE, "cloud", KEILAND_LIBEXECDIR "/cloudsync", NULL, 0U },
	{ 0U, "remote", KEILAND_LIBEXECDIR "/remotefilesd", NULL, 0U }
};

/*
 * Module-wide daemon supervisor state on the event loop thread.
 *
 * Initialized lazily on first tick or spec override, and torn down in
 * kwl_online_daemons_close.
 */
static struct {
	const struct kwl_online_daemon_spec *specs;
	size_t spec_count;
	struct online_daemon_state daemons[ONLINE_DAEMONS_MAX];
	unsigned initialized;
	unsigned accounts_known;
	struct kl_backend_online_account accounts[KL_BACKEND_ACCOUNTS_MAX];
	size_t account_count;
	struct kwl_timer wake_timer;
	unsigned timer_ready;
} online_daemons_state;

static void online_daemons_ensure_init(void);
static int online_daemon_wanted(struct kwl_server *server, const struct kwl_online_daemon_spec *spec);
static int online_daemon_held(const char *kind);
static void online_daemon_step(struct kwl_server *server, struct online_daemon_state *daemon, uint64_t now);
static void online_daemon_running(struct kwl_server *server, struct online_daemon_state *daemon, int wanted, uint64_t now);
static void online_daemon_stop(struct online_daemon_state *daemon, uint64_t now);
static int online_daemon_connected(const struct kwl_server *server, unsigned long long number);
static void online_daemon_start_lent(struct kwl_server *server, struct online_daemon_state *daemon);
static void online_daemon_started(struct kwl_server *server, pid_t pid, int error, void *context);
static uint64_t online_daemon_fail_delay(struct online_daemon_state *daemon, uint64_t now);
static void online_daemons_arm_timer(struct kwl_server *server, uint64_t now);

/*
 * Overrides the daemon specification table for host tests.
 */
void
kwl_online_daemons_set_specs(
	const struct kwl_online_daemon_spec *specs,
	size_t count)
{
	size_t index;

	/* Resets runtime entries to bind cleanly to the supplied table. */
	memset(&online_daemons_state, 0, sizeof(online_daemons_state));
	if (specs == NULL || count == 0U) {
		online_daemons_state.specs = online_default_specs;
		online_daemons_state.spec_count = ONLINE_DAEMONS_MAX;
	} else {
		if (count > ONLINE_DAEMONS_MAX)
			count = ONLINE_DAEMONS_MAX;
		online_daemons_state.specs = specs;
		online_daemons_state.spec_count = count;
	}

	for (index = 0U; index < online_daemons_state.spec_count; index++)
		online_daemons_state.daemons[index].spec = &online_daemons_state.specs[index];
	online_daemons_state.initialized = 1U;
}

/*
 * Updates the cached online account list seen from accountd.
 *
 * Passing NULL marks the account list unreadable while preserving existing
 * running daemons.
 */
void
kwl_online_daemons_accounts(
	struct kwl_server *server,
	const struct kl_backend_online_account *list,
	size_t count)
{
	size_t index;
	int differs;

	(void)server;
	online_daemons_ensure_init();

	/* NULL reports that accountd is currently unreadable. */
	if (list == NULL) {
		online_daemons_state.accounts_known = 0U;
		return;
	}
	if (count > KL_BACKEND_ACCOUNTS_MAX)
		count = KL_BACKEND_ACCOUNTS_MAX;

	/* Re-checks missing executables whenever the account list changes. */
	differs = 0;
	if (online_daemons_state.accounts_known == 0U || count != online_daemons_state.account_count)
		differs = 1;
	else if (count > 0U && memcmp(online_daemons_state.accounts, list, count * sizeof(list[0])) != 0)
		differs = 1;

	if (differs != 0) {
		for (index = 0U; index < online_daemons_state.spec_count; index++)
			online_daemons_state.daemons[index].missing_logged = 0U;
	}

	if (count > 0U)
		memcpy(online_daemons_state.accounts, list, count * sizeof(list[0]));
	online_daemons_state.account_count = count;
	online_daemons_state.accounts_known = 1U;
}

/*
 * Tells whether the readable account list currently has at least one account
 * with the requested use bit enabled.
 */
int
kwl_online_daemons_has_use(
	unsigned use)
{
	size_t index;

	if (online_daemons_state.accounts_known == 0U)
		return 0;

	/* Checks each known account for the requested use bit. */
	for (index = 0U; index < online_daemons_state.account_count; index++) {
		if ((online_daemons_state.accounts[index].uses & use) != 0U)
			return 1;
	}

	/* No matching account enabled. */
	return 0;
}

/*
 * Tells whether a connection is the one lent to the running daemon of this
 * use: not one of an earlier start, not one of a daemon being stopped.
 */
int
kwl_online_daemon_client(
	const struct kwl_client *client,
	unsigned use)
{
	const struct online_daemon_state *daemon;
	size_t index;

	/* The daemon of this use, running and not being stopped, with this number. */
	for (index = 0U; index < online_daemons_state.spec_count; index++) {
		daemon = &online_daemons_state.daemons[index];
		if ((daemon->spec->use & use) == 0U)
			continue;
		if (daemon->pid <= 0 || daemon->stopping != 0U)
			continue;
		if (daemon->client != 0ULL && daemon->client == (unsigned long long)client->number)
			return 1;
	}

	/* Not a daemon's connection. */
	return 0;
}

/*
 * Copies up to capacity readable online accounts into list and returns the
 * number copied.
 */
size_t
kwl_online_daemons_get_accounts(
	struct kl_backend_online_account *list,
	size_t capacity)
{
	size_t count;

	if (list == NULL || capacity == 0U || online_daemons_state.accounts_known == 0U)
		return 0U;

	count = online_daemons_state.account_count;
	if (count > capacity)
		count = capacity;
	if (count > 0U)
		memcpy(list, online_daemons_state.accounts, count * sizeof(list[0]));

	/* Succeeded: copied known accounts. */
	return count;
}

/*
 * Clears any restart backoff wait for the daemon handling use and re-evaluates
 * launching it immediately.
 */
void
kwl_online_daemons_kick(
	struct kwl_server *server,
	unsigned use)
{
	uint64_t now;
	size_t index;

	if (server == NULL || !server->session || server->greeter || server->role != KWL_ROLE_NORMAL)
		return;

	online_daemons_ensure_init();
	now = kwl_milliseconds();

	/* Resets backoff and missing flag for each daemon matching use. */
	for (index = 0U; index < online_daemons_state.spec_count; index++) {
		if ((online_daemons_state.daemons[index].spec->use & use) == 0U)
			continue;
		online_daemons_state.daemons[index].wait_until = 0ULL;
		online_daemons_state.daemons[index].missing_logged = 0U;
		online_daemon_step(server, &online_daemons_state.daemons[index], now);
	}

	online_daemons_arm_timer(server, now);
}

/*
 * Evaluates start, stop and escalation timers for every managed sync daemon.
 */
void
kwl_online_daemons_tick(
	struct kwl_server *server)
{
	uint64_t now;
	size_t index;

	/* Only active in a normal user session. */
	if (server == NULL || !server->session || server->greeter || server->role != KWL_ROLE_NORMAL)
		return;

	online_daemons_ensure_init();
	now = kwl_milliseconds();

	/* Advances each daemon kind independently. */
	for (index = 0U; index < online_daemons_state.spec_count; index++)
		online_daemon_step(server, &online_daemons_state.daemons[index], now);

	/* Schedules the next wake for pending backoffs or SIGKILL deadlines. */
	online_daemons_arm_timer(server, now);
}

/*
 * Handles a reaped child process when it belongs to an online sync daemon.
 *
 * Returns 1 if the child was ours, or 0 otherwise.
 */
int
kwl_online_daemons_child_ended(
	struct kwl_server *server,
	long child,
	int status)
{
	struct online_daemon_state *daemon;
	uint64_t now;
	uint64_t wait_ms;
	size_t index;
	unsigned was_stopping;
	int wanted;

	if (child <= 0)
		return 0;

	online_daemons_ensure_init();

	/* Finds the daemon matching the reaped child PID. */
	daemon = NULL;
	for (index = 0U; index < online_daemons_state.spec_count; index++) {
		if ((long)online_daemons_state.daemons[index].pid == child) {
			daemon = &online_daemons_state.daemons[index];
			break;
		}
	}
	if (daemon == NULL)
		return 0;

	/* One stopped because its connection went restarts after the usual wait, like one that ended by itself. */
	was_stopping = daemon->stopping;
	if (daemon->lost_ms != 0U)
		was_stopping = 0U;
	daemon->pid = 0;
	daemon->stopping = 0U;
	daemon->sigkill_sent = 0U;
	daemon->client = 0ULL;
	daemon->lost_ms = 0U;
	printf("KWL ONLINE ended kind=%s status=%d\n", daemon->spec->kind, status);
	now = kwl_milliseconds();

	/* A child stopped by us is re-evaluated at once without counting against backoff. */
	if (was_stopping != 0U) {
		daemon->wait_until = 0ULL;
		online_daemon_step(server, daemon, now);
		online_daemons_arm_timer(server, now);
		return 1;
	}

	/* Clean exit 0 restarts after 60 s only if still wanted; exit 75 always waits 60 s. */
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
		wanted = online_daemon_wanted(server, daemon->spec);
		if (wanted != 0) {
			daemon->wait_until = now + ONLINE_WAIT_IDLE_MS;
			printf("KWL ONLINE wait kind=%s ms=%llu\n", daemon->spec->kind, (unsigned long long)ONLINE_WAIT_IDLE_MS);
		} else {
			daemon->wait_until = 0ULL;
		}
	} else if (WIFEXITED(status) && WEXITSTATUS(status) == 75) {
		daemon->wait_until = now + ONLINE_WAIT_IDLE_MS;
		printf("KWL ONLINE wait kind=%s ms=%llu\n", daemon->spec->kind, (unsigned long long)ONLINE_WAIT_IDLE_MS);
	} else {
		wait_ms = online_daemon_fail_delay(daemon, now);
		daemon->wait_until = now + wait_ms;
		printf("KWL ONLINE wait kind=%s ms=%llu\n", daemon->spec->kind, (unsigned long long)wait_ms);
	}

	online_daemons_arm_timer(server, now);

	/* Succeeded: child belonged to online daemons. */
	return 1;
}

/*
 * Stops any running managed daemons and disarms timers on compositor exit.
 */
void
kwl_online_daemons_close(
	struct kwl_server *server)
{
	size_t index;

	if (online_daemons_state.initialized == 0U)
		return;

	/* Sends SIGTERM to any active child daemons. */
	for (index = 0U; index < online_daemons_state.spec_count; index++) {
		if (online_daemons_state.daemons[index].pid > 0)
			(void)kill(online_daemons_state.daemons[index].pid, SIGTERM);
	}

	if (server != NULL && online_daemons_state.timer_ready != 0U)
		kwl_timer_wake_at(server, &online_daemons_state.wake_timer, "online-daemons", UINT64_MAX);

	memset(&online_daemons_state, 0, sizeof(online_daemons_state));
}

/* Initializes the default daemon table once. */
static void
online_daemons_ensure_init(
	void)
{
	size_t index;

	if (online_daemons_state.initialized != 0U)
		return;
	online_daemons_state.specs = online_default_specs;
	online_daemons_state.spec_count = ONLINE_DAEMONS_MAX;
	for (index = 0U; index < ONLINE_DAEMONS_MAX; index++)
		online_daemons_state.daemons[index].spec = &online_daemons_state.specs[index];
	online_daemons_state.initialized = 1U;
}

/* Tells whether a daemon kind is currently wanted by accounts, setting, or held marker. */
static int
online_daemon_wanted(
	struct kwl_server *server,
	const struct kwl_online_daemon_spec *spec)
{
	int number;
	int error;

	if (server == NULL || !server->session || server->greeter || server->role != KWL_ROLE_NORMAL)
		return 0;

	/* Account use enables the daemon only while the account list is readable. */
	if (online_daemons_state.accounts_known != 0U && kwl_online_daemons_has_use(spec->use) != 0)
		return 1;

	/* Background key and held marker remain effective even when accountd is unreachable. */
	if (spec->key != NULL) {
		number = 0;
		error = kwl_settings_number(server, spec->key, &number);
		if (error == 0 && number == 1)
			return 1;
	}
	if (online_daemon_held(spec->kind) != 0)
		return 1;

	/* Not wanted. */
	return 0;
}

/* Checks whether ~/.local/share/keiland/<kind>/held exists. */
static int
online_daemon_held(
	const char *kind)
{
	struct stat st;
	const char *home;
	char path[PATH_MAX];
	int written;

	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return 0;
	written = snprintf(path, sizeof(path), "%s/.local/share/keiland/%s/held", home, kind);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;
	if (lstat(path, &st) == 0)
		return 1;

	/* Not present. */
	return 0;
}

/* Advances one daemon kind: starts when due, or sends SIGTERM/SIGKILL when unneeded. */
static void
online_daemon_step(
	struct kwl_server *server,
	struct online_daemon_state *daemon,
	uint64_t now)
{
	char command[PATH_MAX];
	int wanted;
	int written;
	int error;

	wanted = online_daemon_wanted(server, daemon->spec);

	/* A running daemon is only watched. */
	if (daemon->pid > 0) {
		online_daemon_running(server, daemon, wanted, now);
		return;
	}

	if (daemon->starting != 0U || wanted == 0 || daemon->missing_logged != 0U)
		return;

	/* Logs once and avoids re-probing missing executables until the account list changes. */
	if (access(daemon->spec->program, X_OK) != 0) {
		daemon->missing_logged = 1U;
		printf("KWL ONLINE missing kind=%s\n", daemon->spec->kind);
		return;
	}

	if (now < daemon->wait_until)
		return;

	/* A new start: nothing of the last one is kept. */
	daemon->stopping = 0U;
	daemon->sigkill_sent = 0U;
	daemon->client = 0ULL;
	daemon->lost_ms = 0U;

	/* One on a lent connection is started as a program, the others as a command. */
	if (daemon->spec->lent != 0U) {
		daemon->starting = 1U;
		online_daemon_start_lent(server, daemon);
		return;
	}

	/* Spawns the daemon executable through kwl_spawn. */
	written = snprintf(command, sizeof(command), "exec %s", daemon->spec->program);
	if (written < 0 || (size_t)written >= sizeof(command))
		return;
	daemon->starting = 1U;
	error = kwl_spawn(server, command, online_daemon_started, daemon);
	if (error != 0)
		online_daemon_started(server, 0, error, daemon);
}

/*
 * Looks after a running daemon: presses on a stop asked for, stops one no
 * longer wanted, and stops one whose lent connection went and which does
 * not end by itself.
 */
static void
online_daemon_running(
	struct kwl_server *server,
	struct online_daemon_state *daemon,
	int wanted,
	uint64_t now)
{
	int connected;

	/* A stop asked for is pressed on until the program ends. */
	if (daemon->stopping != 0U) {
		if (daemon->sigkill_sent == 0U && now - daemon->stop_sent_ms >= ONLINE_STOP_KILL_MS) {
			daemon->sigkill_sent = 1U;
			(void)kill(daemon->pid, SIGKILL);
		}
		return;
	}

	/* Stops a running daemon only when the account list is readable and it is no longer wanted. */
	if (wanted == 0 && online_daemons_state.accounts_known != 0U) {
		online_daemon_stop(daemon, now);
		return;
	}

	/* A daemon without a lent connection has nothing more to watch. */
	if (daemon->client == 0ULL)
		return;
	connected = online_daemon_connected(server, daemon->client);
	if (connected != 0)
		return;

	/* The connection went: the daemon is given a while to end by itself, then stopped. */
	if (daemon->lost_ms == 0U) {
		daemon->lost_ms = now;
		printf("KWL ONLINE lost kind=%s\n", daemon->spec->kind);
		return;
	}
	if (now - daemon->lost_ms >= ONLINE_LOST_MS)
		online_daemon_stop(daemon, now);
}

/* Asks a running daemon to end; it is killed if it does not in time. */
static void
online_daemon_stop(
	struct online_daemon_state *daemon,
	uint64_t now)
{
	/* SIGTERM now, and the time for SIGKILL from here. */
	daemon->stopping = 1U;
	daemon->stop_sent_ms = now;
	daemon->sigkill_sent = 0U;
	(void)kill(daemon->pid, SIGTERM);
}

/* Tells whether the connection of this number is still there. */
static int
online_daemon_connected(
	const struct kwl_server *server,
	unsigned long long number)
{
	const struct kwl_client *client;

	/* Each connection; a number is never used again. */
	for (client = server->clients; client != NULL; client = client->next) {
		if ((unsigned long long)client->number == number)
			return 1;
	}

	/* Gone. */
	return 0;
}

/*
 * Starts a daemon on a connection the compositor makes: one end of a socket
 * pair becomes its client here, the other the program's.  Every failure is
 * heard as a failed start; the compositor's end of a failed one ends by
 * itself when the other end closes.
 */
static void
online_daemon_start_lent(
	struct kwl_server *server,
	struct online_daemon_state *daemon)
{
	struct kwl_client *client;
	int pair[2];
	int error;

	/* The pair: the compositor keeps one end, the program gets the other. */
	error = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair);
	if (error != 0) {
		online_daemon_started(server, 0, errno, daemon);
		return;
	}

	/* The compositor's end is a connection first, known by its number. */
	client = kwl_client_lend(server, pair[0]);
	if (client == NULL) {
		error = errno;
		(void)close(pair[1]);
		online_daemon_started(server, 0, error, daemon);
		return;
	}
	daemon->client = (unsigned long long)client->number;
	printf("KWL CLIENT client=%llu online=%s\n", daemon->client, daemon->spec->kind);

	/* The program on the other end (the start closes it here, also when it fails). */
	error = kwl_spawn_connected(server, daemon->spec->program, "--session", pair[1], online_daemon_started, daemon);
	if (error != 0)
		online_daemon_started(server, 0, error, daemon);
}

/* Completes an asynchronous start of an online sync daemon. */
static void
online_daemon_started(
	struct kwl_server *server,
	pid_t pid,
	int error,
	void *context)
{
	struct online_daemon_state *daemon;
	uint64_t now;
	uint64_t wait_ms;

	daemon = context;
	if (daemon == NULL)
		return;
	daemon->starting = 0U;
	now = kwl_milliseconds();

	/* Treats spawn failures with the crash backoff without permanently giving up. */
	if (error != 0 || pid <= 0) {
		daemon->pid = 0;
		daemon->client = 0ULL;
		wait_ms = online_daemon_fail_delay(daemon, now);
		daemon->wait_until = now + wait_ms;
		printf("KWL ONLINE wait kind=%s ms=%llu\n", daemon->spec->kind, (unsigned long long)wait_ms);
		online_daemons_arm_timer(server, now);
		return;
	}

	daemon->pid = pid;
	printf("KWL ONLINE start kind=%s\n", daemon->spec->kind);

	/* Re-checks immediately in case the kind stopped being wanted mid-spawn. */
	online_daemon_step(server, daemon, now);
	online_daemons_arm_timer(server, now);
}

/* Computes the crash restart delay (2 s, or 10 min after >4 failures in 1 min). */
static uint64_t
online_daemon_fail_delay(
	struct online_daemon_state *daemon,
	uint64_t now)
{
	uint64_t wait_ms;

	if (daemon->fail_n < ONLINE_BURST_LIMIT) {
		daemon->fail_at[daemon->fail_n++] = now;
		return ONLINE_WAIT_CRASH_MS;
	}

	/* More than 4 failures inside 60 s triggers a 10-minute backoff without permanent stop. */
	wait_ms = ONLINE_WAIT_CRASH_MS;
	if (now - daemon->fail_at[daemon->fail_pos] < ONLINE_BURST_WINDOW_MS)
		wait_ms = ONLINE_WAIT_BURST_MS;
	daemon->fail_at[daemon->fail_pos] = now;
	daemon->fail_pos = (daemon->fail_pos + 1U) % ONLINE_BURST_LIMIT;

	/* Returns the chosen delay in milliseconds. */
	return wait_ms;
}

/* Arms the wake timer for the earliest restart, SIGKILL deadline or look for a held marker. */
static void
online_daemons_arm_timer(
	struct kwl_server *server,
	uint64_t now)
{
	const struct online_daemon_state *daemon;
	uint64_t earliest;
	uint64_t due;
	size_t index;
	int wanted;

	if (server == NULL)
		return;

	earliest = UINT64_MAX;
	for (index = 0U; index < online_daemons_state.spec_count; index++) {
		daemon = &online_daemons_state.daemons[index];
		if (daemon->pid > 0 && daemon->stopping != 0U && daemon->sigkill_sent == 0U) {
			due = daemon->stop_sent_ms + ONLINE_STOP_KILL_MS;
			if (due < earliest)
				earliest = due;
		} else if (daemon->pid > 0 && daemon->stopping == 0U && daemon->lost_ms != 0U) {
			due = daemon->lost_ms + ONLINE_LOST_MS;
			if (due < earliest)
				earliest = due;
		} else if (daemon->pid == 0 && daemon->starting == 0U && daemon->missing_logged == 0U) {
			/* A wanted kind in backoff starts when its wait ends; any other is looked at again soon. */
			due = now + ONLINE_LOOK_MS;
			if (daemon->wait_until > now) {
				wanted = online_daemon_wanted(server, daemon->spec);
				if (wanted != 0)
					due = daemon->wait_until;
			}
			if (due < earliest)
				earliest = due;
		}
	}

	online_daemons_state.timer_ready = 1U;
	kwl_timer_wake_at(server, &online_daemons_state.wake_timer, "online-daemons", earliest);
}
