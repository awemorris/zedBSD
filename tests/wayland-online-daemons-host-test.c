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
 * re-enabling before a stopped child exits.  The daemon on a lent connection:
 * which connection is believed, its failed starts, and a connection that
 * goes while the program stays.  The start of spawn.c that lends the
 * connection is run for real, on this program itself.  The daemon of Remote
 * Files (remotefilesd) is started by its held marker alone, by no account.
 *
 * Built and run by tests/wayland-online-daemons-host-test.sh.
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/role.h"
#include "userland/desktop/wayland/activation.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/desktop/paths.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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
static int key_calendar_default;

static struct {
	char cmd[512];
	char argument[32];
	pid_t pid;
	unsigned lent;
} fake_spawns[TEST_SPAWNS_MAX];
static unsigned fake_spawn_count;
static pid_t next_fake_pid = 10000;
static int fake_spawn_error;

static struct {
	pid_t pid;
	int sig;
} fake_signals[TEST_SIGNALS_MAX];
static unsigned fake_signal_count;

/* The failures asked for of the lent start, and a start not yet completed. */
static int fake_socketpair_error;
static int fake_lend_error;
static int fake_connected_error;
static int fake_started_error;
static int fake_defer;
static kwl_spawn_fn *fake_deferred_then;
static void *fake_deferred_context;
static uint64_t last_lent_number;

/* The start of spawn.c as it is, under another name (the script renames it). */
int spawn_real_connected(struct kwl_server *server, const char *path, const char *argument, int descriptor, kwl_spawn_fn *then, void *context);

/* What the real start told. */
static pid_t real_pid;
static int real_error = -1;

int __real_socketpair(int domain, int type, int protocol, int pair[2]);

/* Fails the pair when asked. */
int
__wrap_socketpair(
	int domain,
	int type,
	int protocol,
	int pair[2])
{
	if (fake_socketpair_error != 0) {
		errno = EMFILE;
		return -1;
	}
	return __real_socketpair(domain, type, protocol, pair);
}

/* Makes a connection the compositor lends, as client-lend.c does. */
struct kwl_client *
kwl_client_lend(
	struct kwl_server *server,
	int descriptor)
{
	struct kwl_client *client;

	(void)close(descriptor);
	if (fake_lend_error != 0) {
		errno = ENOMEM;
		return NULL;
	}
	client = calloc(1U, sizeof(*client));
	if (client == NULL) {
		errno = ENOMEM;
		return NULL;
	}
	client->server = server;
	client->fd = -1;
	client->number = ++server->client_serial;
	client->next = server->clients;
	server->clients = client;
	last_lent_number = client->number;
	return client;
}

/* Stands in for the lent start: records it and takes the descriptor. */
int
kwl_spawn_connected(
	struct kwl_server *server,
	const char *path,
	const char *argument,
	int descriptor,
	kwl_spawn_fn *then,
	void *context)
{
	pid_t pid;

	(void)close(descriptor);
	if (fake_connected_error != 0)
		return fake_connected_error;
	pid = next_fake_pid++;
	if (fake_spawn_count < TEST_SPAWNS_MAX) {
		(void)snprintf(fake_spawns[fake_spawn_count].cmd, sizeof(fake_spawns[0].cmd), "%s", path);
		(void)snprintf(fake_spawns[fake_spawn_count].argument, sizeof(fake_spawns[0].argument), "%s", argument);
		fake_spawns[fake_spawn_count].pid = pid;
		fake_spawns[fake_spawn_count].lent = 1U;
		fake_spawn_count++;
	}
	if (fake_defer != 0) {
		fake_deferred_then = then;
		fake_deferred_context = context;
		return 0;
	}
	if (fake_started_error != 0)
		then(server, 0, fake_started_error, context);
	else
		then(server, pid, 0, context);
	return 0;
}

/* spawn.c's token for a command; the real start of a connected program asks for none. */
int
kwl_activation_issue(
	struct kwl_server *server,
	const char *app_id,
	const char *via,
	char *token,
	size_t size)
{
	(void)server;
	(void)app_id;
	(void)via;
	(void)token;
	(void)size;
	return ENOSYS;
}

/* Without the file I/O thread spawn.c runs a start at once. */
int
kwl_io_file_submit(
	struct kwl_server *server,
	struct kwl_lane_job *job,
	const struct kwl_lane_ops *ops,
	uint64_t key)
{
	(void)server;
	(void)job;
	(void)ops;
	(void)key;
	return ENOSYS;
}

/* Hears the real start. */
static void
real_started(
	struct kwl_server *server,
	pid_t pid,
	int error,
	void *context)
{
	(void)server;
	(void)context;
	real_pid = pid;
	real_error = error;
}

/* The program the real start runs: answers over its connection with what its environment names. */
static int
child_report(void)
{
	const char *socket_number;
	const char *directory;
	const char *display;
	const char *token;
	char line[512];
	char question[16];
	ssize_t got;
	int written;
	int descriptor;

	socket_number = getenv("WAYLAND_SOCKET");
	directory = getenv("XDG_RUNTIME_DIR");
	display = getenv("WAYLAND_DISPLAY");
	token = getenv("XDG_ACTIVATION_TOKEN");
	if (socket_number == NULL || directory == NULL || display == NULL)
		return 3;
	if (token == NULL)
		token = "-";
	descriptor = atoi(socket_number);
	got = read(descriptor, question, sizeof(question) - 1U);
	if (got <= 0)
		return 4;
	question[got] = '\0';
	written = snprintf(line, sizeof(line), "%s %s %s %s", question, directory, display, token);
	if (written < 0 || (size_t)written >= sizeof(line))
		return 5;
	if (write(descriptor, line, (size_t)written) != (ssize_t)written)
		return 6;
	return 0;
}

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
	if (strcmp(name, "calendar.background") == 0) {
		*number = key_calendar_default;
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
		fake_spawns[fake_spawn_count].argument[0] = '\0';
		fake_spawns[fake_spawn_count].lent = 0U;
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

/* Takes one connection away, as the compositor does when it ends. */
static void
drop_client(
	struct kwl_server *server,
	uint64_t number)
{
	struct kwl_client **link;
	struct kwl_client *client;

	link = &server->clients;
	while (*link != NULL && (*link)->number != number)
		link = &(*link)->next;
	client = *link;
	if (client == NULL)
		return;
	*link = client->next;
	free(client);
}

/* Whether a signal went to a program. */
static int
signalled(
	pid_t pid,
	int sig)
{
	unsigned index;

	for (index = 0U; index < fake_signal_count; index++) {
		if (fake_signals[index].pid == pid && fake_signals[index].sig == sig)
			return 1;
	}
	return 0;
}

/* Whether the connection of this number is believed as the daemon of this use. */
static int
is_daemon(
	uint64_t number,
	unsigned use)
{
	struct kwl_client *client;
	int result;

	client = calloc(1U, sizeof(*client));
	if (client == NULL)
		return -1;
	client->number = number;
	result = kwl_online_daemon_client(client, use);
	free(client);
	return result;
}

/* Starts the table again from nothing, with mail wanted by its key. */
static void
lent_again(
	struct kwl_server *server,
	const struct kwl_online_daemon_spec *specs)
{
	kwl_online_daemons_close(server);
	kwl_online_daemons_set_specs(specs, 3U);
	reset_events();
}

/* The pid of the last start of a command naming program, 0 without one. */
static pid_t
spawned(
	const char *program)
{
	unsigned index;
	pid_t pid;

	pid = 0;
	for (index = 0U; index < fake_spawn_count; index++) {
		if (strstr(fake_spawns[index].cmd, program) != NULL)
			pid = fake_spawns[index].pid;
	}
	return pid;
}

/* The default table's remotefilesd: no account starts it, its held marker does. */
static void
remote_checks(
	struct kwl_server *server,
	const char *directory,
	const char *home)
{
	static const char *const parts[] = { "/.local", "/.local/share", "/.local/share/keiland", "/.local/share/keiland/remote" };
	struct kl_backend_online_account accts[1];
	char program[300];
	char path[320];
	char held[320];
	size_t index;
	pid_t pid;
	int st_sig;

	st_sig = status_signal();
	(void)snprintf(program, sizeof(program), "%s/remotefilesd", directory);
	for (index = 0U; index < sizeof(parts) / sizeof(parts[0]); index++) {
		(void)snprintf(path, sizeof(path), "%s%s", home, parts[index]);
		(void)mkdir(path, 0700);
	}
	(void)snprintf(held, sizeof(held), "%s/.local/share/keiland/remote/held", home);
	(void)unlink(held);
	check(make_exec_file(program) == 0, "remotefilesd fake binary created");

	kwl_online_daemons_set_specs(NULL, 0U);
	key_calendar_default = 0;
	reset_events();
	kwl_online_daemons_accounts(server, accts, 0U);
	kwl_online_daemons_tick(server);
	check(spawned(program) == 0, "no account and no held marker start no remotefilesd");

	make_account(&accts[0], "11111111111111111111111111111111", KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR | KL_ONLINE_USE_STORAGE);
	kwl_online_daemons_accounts(server, accts, 1U);
	reset_events();
	kwl_online_daemons_tick(server);
	check(spawned(program) == 0, "an account with every use starts no remotefilesd");

	check(make_empty_file(held) == 0, "remote held marker created");
	reset_events();
	kwl_online_daemons_tick(server);
	pid = spawned(program);
	check(pid != 0, "the held marker starts remotefilesd");

	(void)unlink(held);
	reset_events();
	kwl_online_daemons_tick(server);
	check(signalled(pid, SIGTERM), "without its held marker remotefilesd gets SIGTERM");
	check(kwl_online_daemons_child_ended(server, (long)pid, st_sig) == 1, "remotefilesd end recognized");

	kwl_online_daemons_accounts(server, NULL, 0U);
	check(make_empty_file(held) == 0, "remote held marker created again");
	reset_events();
	kwl_online_daemons_tick(server);
	check(spawned(program) != 0, "the held marker starts remotefilesd while the account list is unreadable");

	(void)unlink(held);
	(void)unlink(program);
	kwl_online_daemons_close(server);
}

/* The daemon on a lent connection. */
static void
lent_checks(
	struct kwl_server *server,
	struct kwl_online_daemon_spec *specs)
{
	struct kl_backend_online_account accts[1];
	uint64_t number;
	uint64_t old_number;
	pid_t pid;
	int st_err;
	int st_sig;

	st_err = status_exit(1);
	st_sig = status_signal();
	key_mail_bg = 1;
	key_cal_bg = 0;
	key_cloud_bg = 0;
	specs[0].lent = 1U;

	/* Mail on a lent connection, believed by its number alone and only as mail. */
	lent_again(server, specs);
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U && fake_spawns[0].lent == 1U, "mail is started on a lent connection");
	check(strcmp(fake_spawns[0].argument, "--session") == 0, "the lent start has its argument");
	number = last_lent_number;
	pid = fake_spawns[0].pid;
	check(is_daemon(number, KL_ONLINE_USE_MAIL) == 1, "the lent connection is the mail daemon");
	check(is_daemon(number, KL_ONLINE_USE_CALENDAR) == 0, "it is not the calendar daemon");
	check(is_daemon(number + 1000U, KL_ONLINE_USE_MAIL) == 0, "another connection is not the mail daemon");

	/* The others start as before. */
	key_cal_bg = 1;
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U && fake_spawns[0].lent == 0U && strncmp(fake_spawns[0].cmd, "exec ", 5U) == 0, "calendar starts as a command");
	key_cal_bg = 0;

	/* Its connection goes and it stays: stopped after 10 s, killed 10 s later. */
	drop_client(server, number);
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_signal_count == 0U, "a lost connection is not stopped at once");
	check(last_timer_due <= fake_now_ms + 10000ULL, "the timer waits for the lost daemon");
	fake_now_ms += 9999ULL;
	kwl_online_daemons_tick(server);
	check(fake_signal_count == 0U, "a lost daemon has 10 s to end by itself");
	fake_now_ms += 1ULL;
	kwl_online_daemons_tick(server);
	check(fake_signal_count >= 1U && fake_signals[0].pid == pid && fake_signals[0].sig == SIGTERM, "a lost daemon gets SIGTERM after 10 s");
	check(is_daemon(number, KL_ONLINE_USE_MAIL) == 0, "a daemon being stopped is not believed");
	fake_now_ms += 10000ULL;
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_signal_count >= 1U && fake_signals[0].pid == pid && fake_signals[0].sig == SIGKILL, "a lost daemon is killed after 10 s more");

	/* Ended: it waits as after a failure, then starts on a new connection. */
	reset_events();
	check(kwl_online_daemons_child_ended(server, (long)pid, st_sig) == 1, "lost daemon end recognized");
	check(fake_spawn_count == 0U, "a lost daemon does not restart at once");
	fake_now_ms += 2000ULL;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U && fake_spawns[0].lent == 1U, "it restarts on a new connection");
	old_number = number;
	number = last_lent_number;
	pid = fake_spawns[0].pid;
	check(number != old_number && is_daemon(number, KL_ONLINE_USE_MAIL) == 1, "the new connection is believed");
	check(is_daemon(old_number, KL_ONLINE_USE_MAIL) == 0, "the old number is not believed");

	/* No longer wanted: stopping, then ended. */
	make_account(&accts[0], "11111111111111111111111111111111", KL_ONLINE_USE_STORAGE);
	key_mail_bg = 0;
	kwl_online_daemons_accounts(server, accts, 0U);
	reset_events();
	kwl_online_daemons_tick(server);
	check(signalled(pid, SIGTERM), "an unwanted lent daemon gets SIGTERM");
	check(is_daemon(number, KL_ONLINE_USE_MAIL) == 0, "stopping: not believed");
	check(kwl_online_daemons_child_ended(server, (long)pid, st_sig) == 1, "unwanted daemon end recognized");
	check(is_daemon(number, KL_ONLINE_USE_MAIL) == 0, "ended: not believed");

	/* While the start has not come back, the connection is not believed yet. */
	key_mail_bg = 1;
	lent_again(server, specs);
	fake_defer = 1;
	kwl_online_daemons_tick(server);
	number = last_lent_number;
	check(fake_spawn_count == 1U && is_daemon(number, KL_ONLINE_USE_MAIL) == 0, "starting: not believed");
	pid = fake_spawns[0].pid;
	fake_defer = 0;
	fake_deferred_then(server, pid, 0, fake_deferred_context);
	check(is_daemon(number, KL_ONLINE_USE_MAIL) == 1, "started: believed");
	check(kwl_online_daemons_child_ended(server, (long)pid, st_err) == 1, "daemon end recognized");
	check(is_daemon(number, KL_ONLINE_USE_MAIL) == 0, "ended by itself: not believed");

	/* Each failed start waits, then tries again. */
	lent_again(server, specs);
	fake_socketpair_error = 1;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "no pair, no start");
	fake_socketpair_error = 0;
	fake_now_ms += 2000ULL;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U, "after a failed pair it starts again");

	lent_again(server, specs);
	fake_lend_error = 1;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "no client, no start");
	fake_lend_error = 0;
	fake_now_ms += 2000ULL;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U, "after a failed client it starts again");

	lent_again(server, specs);
	fake_connected_error = EAGAIN;
	kwl_online_daemons_tick(server);
	number = last_lent_number;
	check(fake_spawn_count == 0U && is_daemon(number, KL_ONLINE_USE_MAIL) == 0, "a start not asked for leaves no daemon");
	fake_connected_error = 0;
	fake_now_ms += 2000ULL;
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U, "after a start not asked for it starts again");

	lent_again(server, specs);
	fake_started_error = ENOEXEC;
	kwl_online_daemons_tick(server);
	number = last_lent_number;
	check(is_daemon(number, KL_ONLINE_USE_MAIL) == 0, "a start that failed leaves no daemon");
	fake_started_error = 0;
	fake_now_ms += 2000ULL;
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U, "after a failed start it starts again");

	kwl_online_daemons_close(server);
}

/* The start of spawn.c that lends the connection, run on this program. */
static void
connected_checks(
	struct kwl_server *server,
	const char *self)
{
	char expected[512];
	char answer[512];
	ssize_t got;
	int pair[2];
	int status;
	int error;

	(void)snprintf(server->socket_path, sizeof(server->socket_path), "%s", "/run/user/test/wayland-7");
	(void)setenv("XDG_ACTIVATION_TOKEN", "stale", 1);
	error = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair);
	check(error == 0, "pair for the real start");
	if (error != 0)
		return;
	error = spawn_real_connected(server, self, "--session", pair[1], real_started, NULL);
	check(error == 0 && real_error == 0 && real_pid > 0, "the real start starts the program");
	check(fcntl(pair[1], F_GETFD) < 0, "the start takes the descriptor");
	check(write(pair[0], "ask", 3U) == 3, "the compositor's end writes");
	got = read(pair[0], answer, sizeof(answer) - 1U);
	if (got < 0)
		got = 0;
	answer[got] = '\0';
	(void)snprintf(expected, sizeof(expected), "ask /run/user/test wayland-7 -");
	check(strcmp(answer, expected) == 0, "the program has WAYLAND_SOCKET, XDG_RUNTIME_DIR and WAYLAND_DISPLAY, and no old token");
	status = -1;
	if (real_pid > 0)
		(void)waitpid(real_pid, &status, 0);
	check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the program ends well");
	(void)close(pair[0]);
	(void)unsetenv("XDG_ACTIVATION_TOKEN");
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

	if (argc == 2 && strcmp(argv[1], "--session") == 0)
		return child_report();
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

	/* The default table keeps calendarsync with no account while calendar.background is 1. */
	kwl_online_daemons_set_specs(NULL, 0U);
	server->session = 1;
	check(make_exec_file(prog_cal) == 0, "calendarsync fake binary created");
	kwl_online_daemons_accounts(server, accts, 0U);
	key_calendar_default = 0;
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 0U, "calendar.background 0 with no account starts nothing");
	key_calendar_default = 1;
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U && strstr(fake_spawns[0].cmd, prog_cal) != NULL, "calendar.background 1 with no account starts calendarsync");
	kwl_online_daemons_close(server);
	remote_checks(server, argv[1], home_dir);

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
	specs[0].lent = 0U;
	specs[1].lent = 0U;
	specs[2].lent = 0U;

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

	/* With a kind not running, the watcher asks for another pass within 5 s and not within 1 s. */
	check(last_timer_due <= fake_now_ms + 5000ULL, "a kind that is not running is looked at again within 5 s");
	check(last_timer_due >= fake_now_ms + 1000ULL, "it is not looked at more than once a second");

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

	/* No other event comes: the pass the timer brings finds the marker. */
	fake_now_ms = last_timer_due;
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

	/* A kind that waits and is not wanted is still looked at, so a marker made meanwhile is seen. */
	kwl_online_daemons_accounts(server, accts, 1U);
	reset_events();
	check(kwl_online_daemons_child_ended(server, (long)cloud_pid, st_75) == 1, "cloud exit 75 while unwanted handled");
	check(last_timer_due <= fake_now_ms + 5000ULL, "an unwanted kind in its wait is looked at within 5 s");
	kwl_online_daemons_accounts(server, accts, 2U);
	kwl_online_daemons_tick(server);
	fake_now_ms += 60000ULL;
	reset_events();
	kwl_online_daemons_tick(server);
	check(fake_spawn_count == 1U, "cloud starts again after that wait");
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

	/* 9. The daemon on a lent connection, then the real start that lends one. */
	lent_checks(server, specs);
	connected_checks(server, argv[0]);
	while (server->clients != NULL)
		drop_client(server, server->clients->number);
	free(server);

	printf("online-daemons: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}
