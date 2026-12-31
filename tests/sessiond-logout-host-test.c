/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the order of a Log Out in sessiond
 * (userland/desktop/sessiond/session.c, seat.c, sweep-rules.c): the new
 * greeter's OPEN is answered only after the processes of the session before
 * are gone, the session is killed when it does not end, and the machine is
 * not left waiting when they cannot be confirmed gone.
 *
 * The real session.c and seat.c are included here and run against a
 * session of the test's own (a shell script).  The greeter is a stub that
 * takes a seat socket, asks for one input node on it (which is not there,
 * so the answer is FAIL 2) and a thread notes when the answer comes and
 * whether a process of the session is still there.
 *
 * The calls that could reach beyond the test are replaced before the
 * sources are included.  kill is the one that matters: sessiond's sweep
 * sends kill(-1, ...), which on the host would end every process of the
 * person running the test.  test_kill reads -1 as the group of the
 * session it started and lets through only that group and the sweep's
 * children; anything else ends the test.  "guard" checks that before any
 * session is run, with a sender that only writes down what it was given.
 *
 *   sh tests/sessiond-logout-host-test.sh
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>
#include <uapi/gpu.h>
#include <uapi/input.h>
#include <uapi/system.h>

#include "userland/base/service/service-config.h"

/* The most sweep children and log lines a scenario keeps. */
#define TEST_SWEEPERS		8U
#define TEST_LINES		128U
#define TEST_LINE		256U

/* The exit status of a process that test_kill ended. */
#define TEST_REFUSED		99

/* The process the faked list of processes holds, when it holds one. */
#define TEST_LISTED_PID		500

/* What the faked list of processes holds: none, one each time, one the first time only, or it cannot be read. */
#define TEST_LIST_EMPTY		0
#define TEST_LIST_ONE		1
#define TEST_LIST_ONCE		2
#define TEST_LIST_FAILS		3

/* How long one scenario may run before its processes are ended, in milliseconds. */
#define TEST_SCENARIO_MS	30000LL

/* What the processes of a scenario share (the sweep runs in a child). */
struct test_shared {
	int refused;
	int sweep_killed;
};

/* What one scenario saw. */
struct test_seen {
	long long prepared_ms;
	long long go_ms;
	long long answered_ms;
	int answered;
	int alive_at_answer;
	int prepares;
	int waited;
};

static struct test_shared *test_shared;
static struct test_seen test_seen;

/* The session's process (its group), the sweep's children, and whether the sweep runs. */
static volatile pid_t test_session;
static volatile pid_t test_sweepers[TEST_SWEEPERS];
static volatile unsigned test_sweeper_count;
static int test_sweeping;

/* What a scenario asks of the replaced calls. */
static int test_stop_first_sweeper;
static int test_report_left;
static int test_list;

/*
 * A stop of sessiond: the pipe that wakes the loop, when it was asked (the
 * session's script says when by making a file), and how often a node of the
 * fake input directory was given back to the console.
 */
static int test_stop_wanted;
static volatile long long test_stop_at;
static int test_stop_pipe[2] = { -1, -1 };
static unsigned test_console_nodes;

/* The descriptor that stands for the system's device, and how often its list was read. */
static int test_system = -1;
static unsigned test_listings;

/* The greeter's end of its seat socket, -1 until it has one. */
static volatile int test_seat_end = -1;

/* Set once the scenario is over, so that the watching thread ends. */
static volatile int test_done;

/* The lines sessiond logged. */
static char test_lines[TEST_LINES][TEST_LINE];
static unsigned test_line_count;

/* The directory of the running scenario. */
static char test_directory[512];

/* The failures of the running scenario. */
static unsigned test_failures;

static int test_real_send(pid_t target, int signal_number);

/* Where test_kill sends what it allows; the guard check writes it down instead. */
static int (*test_sender)(pid_t target, int signal_number) = test_real_send;

static int test_kill(pid_t pid, int signal_number);
static pid_t test_fork(void);
static int test_initgroups(const char *name, gid_t group);
static struct utmpx *test_pututxline(const struct utmpx *record);
static void test_syslog(int priority, const char *format, ...);
static int test_execv(const char *path, char *const *arguments);
static int test_chown(const char *path, uid_t owner, gid_t group);
static int test_chmod(const char *path, mode_t mode);
static int test_open(const char *path, int flags, ...);
static int test_ioctl(int descriptor, unsigned long request, void *argument);
static DIR *test_opendir(const char *path);
static int test_stat(const char *path, struct stat *status);
static int test_unlink(const char *path);

/*
 * From here to the end of the included sources, the calls that could reach
 * beyond the test are the test's own.  The test's script looks at the
 * preprocessed text between these two markers.
 */
int test_replaced_begin;
#define kill		test_kill
#define fork		test_fork
#define initgroups	test_initgroups
#define pututxline	test_pututxline
#define syslog		test_syslog
#define execv		test_execv
#define chown		test_chown
#define chmod		test_chmod
/* The seat's input nodes are the test's: the host's are not looked at. */
#define opendir(path)		test_opendir(path)
#define stat(path, status)	test_stat(path, status)
#include LOGOUT_SEAT_C
#undef opendir
#undef stat
/* The sweep's count reads the system's list of processes, which the test stands in for. */
#define open		test_open
#define ioctl		test_ioctl
#define unlink		test_unlink
#include LOGOUT_SESSION_C
#undef open
#undef ioctl
#undef unlink
#include LOGOUT_MAIN_C
#undef kill
#undef fork
#undef initgroups
#undef pututxline
#undef syslog
#undef execv
#undef chown
#undef chmod
int test_replaced_end;

static long long test_clock(void);
static void test_check(int condition, const char *name, const char *what);
static int test_logged(const char *part);
static const char *test_first_logged(const char *part);
static void *test_watch(void *argument);
static void test_write_script(const char *name, const char *body);
static void test_write_input_node(void);
static int test_group_gone(long long limit_ms);
static void test_answer_greeter(void);
static int test_scenario(const char *name);
static int test_record(pid_t target, int signal_number);
static int test_refusal(pid_t session, pid_t pid);
static int test_guard(void);

/* The last target test_kill passed on, in the guard check. */
static pid_t test_recorded_target;
static unsigned test_recorded;

/* The real kill, which never gets a target that means more than one process of the test's. */
static int
test_real_send(
	pid_t target,
	int signal_number)
{
	int result;

	/* -1, 0 and 1 reach beyond the test: they are never given. */
	if (target >= -1 && target <= 1) {
		printf("FAIL the real kill was given %ld\n", (long)target);
		fflush(stdout);
		_exit(TEST_REFUSED);
	}

	/* The signal goes to the test's own processes. */
	result = kill(target, signal_number);
	return result;
}

/*
 * sessiond's kill: -1 is the session's process group, and only that group,
 * the session and the sweep's children are let through.
 */
static int
test_kill(
	pid_t pid,
	int signal_number)
{
	unsigned index;
	pid_t session;
	int allowed;
	int result;

	/* A sweep that reports the processes as left, whatever is there. */
	if (test_report_left && pid == -1 && signal_number == 0)
		return 0;

	/* Without a session of the test's own nothing is sent. */
	session = test_session;
	allowed = 0;
	if (session > 1) {
		if (pid == -1 || pid == session || pid == -session)
			allowed = 1;
		for (index = 0U; index < test_sweeper_count; index++) {
			if (pid > 1 && pid == test_sweepers[index])
				allowed = 1;
		}
	}

	/* Anything else ends the test. */
	if (!allowed) {
		printf("FAIL kill refused pid=%ld signal=%d session=%ld\n", (long)pid, signal_number, (long)session);
		fflush(stdout);
		test_shared->refused = 1;
		_exit(TEST_REFUSED);
	}

	/* The sweep's SIGKILL to every process of the user, which the quick case must not send. */
	if (pid == -1 && signal_number == SIGKILL)
		test_shared->sweep_killed = 1;

	/* -1 is the session's group. */
	if (pid == -1)
		pid = -session;
	result = test_sender(pid, signal_number);
	return result;
}

/* sessiond's fork: the first child is the session; children made while sweeping are noted. */
static pid_t
test_fork(
	void)
{
	pid_t child;
	int stop_here;

	/* A child that is to stop as soon as it starts. */
	stop_here = 0;
	if (test_stop_first_sweeper && test_sweeping && test_sweeper_count == 0U)
		stop_here = 1;

	/* The fork itself. */
	child = fork();
	if (child == 0) {
		if (stop_here)
			(void)raise(SIGSTOP);
		return 0;
	}

	/* Which child it is. */
	if (child > 0) {
		if (test_session == 0) {
			test_session = child;
		} else if (test_sweeping && test_sweeper_count < TEST_SWEEPERS) {
			test_sweepers[test_sweeper_count] = child;
			test_sweeper_count++;
		}
	}

	/* Succeeded: the parent's answer, or fork's own refusal. */
	return child;
}

static int
test_initgroups(
	const char *name,
	gid_t group)
{
	(void)name;
	(void)group;
	return 0;
}

static struct utmpx *
test_pututxline(
	const struct utmpx *record)
{
	(void)record;
	return NULL;
}

static void
test_syslog(
	int priority,
	const char *format,
	...)
{
	(void)priority;
	(void)format;
}

/* No program sessiond would run is on the host: it fails as such. */
static int
test_execv(
	const char *path,
	char *const *arguments)
{
	(void)path;
	(void)arguments;
	errno = ENOENT;
	return -1;
}

static int
test_chown(
	const char *path,
	uid_t owner,
	gid_t group)
{
	(void)path;
	(void)owner;
	(void)group;
	return 0;
}

static int
test_chmod(
	const char *path,
	mode_t mode)
{
	int match;

	/* Which input node is given back to the console. */
	match = strncmp(path, "/dev/input/event", 16);
	if (match == 0 && mode == 0640)
		test_console_nodes++;
	return 0;
}

/* The input devices' directory is one of the test's own, holding one node. */
static DIR *
test_opendir(
	const char *path)
{
	char fake[600];
	int match;

	/* Only the input directory is replaced. */
	match = strcmp(path, "/dev/input");
	if (match != 0)
		return opendir(path);
	(void)snprintf(fake, sizeof(fake), "%s/input", test_directory);
	return opendir(fake);
}

/* A node of the input directory is root's alone, as devfs makes it when the machine boots into the graphical login. */
static int
test_stat(
	const char *path,
	struct stat *status)
{
	int match;

	/* Other paths are the host's. */
	match = strncmp(path, "/dev/input/", 11);
	if (match != 0)
		return stat(path, status);
	memset(status, 0, sizeof(*status));
	status->st_mode = S_IFCHR | 0600;
	return 0;
}

/* The system's device is a descriptor of the test's own; other paths are opened as asked. */
static int
test_open(
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	char record[600];
	mode_t mode;
	int match;

	/* The list of processes is not the host's. */
	match = strcmp(path, "/dev/system");
	if (match == 0) {
		test_system = open("/dev/null", O_RDONLY | O_CLOEXEC);
		return test_system;
	}

	/* The record of a running session is in the scenario's directory. */
	match = strcmp(path, KERN_SESSION_RUNNING);
	if (match == 0) {
		(void)snprintf(record, sizeof(record), "%s/record", test_directory);
		path = record;
	}

	/* A file that may be made has a mode. */
	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = va_arg(arguments, mode_t);
		va_end(arguments);
	}
	return open(path, flags, mode);
}

/* sessiond removes the record of a running session from the scenario's directory; other files as asked. */
static int
test_unlink(
	const char *path)
{
	char record[600];
	int match;

	match = strcmp(path, KERN_SESSION_RUNNING);
	if (match == 0) {
		(void)snprintf(record, sizeof(record), "%s/record", test_directory);
		path = record;
	}
	return unlink(path);
}

/* The system's list of processes: what the scenario says, and never the host's. */
static int
test_ioctl(
	int descriptor,
	unsigned long request,
	void *argument)
{
	struct process_info *info;
	int listed;

	/* Nothing else is asked of a device by the included sources. */
	if (descriptor != test_system || request != KERN_SYSTEM_GET_PROCESS) {
		errno = ENOTTY;
		return -1;
	}
	info = argument;

	/* Each read of the list starts before the first process. */
	if (info->pid == 0)
		test_listings++;
	if (test_list == TEST_LIST_FAILS) {
		errno = EIO;
		return -1;
	}

	/* The one process of the user, when the list holds it. */
	listed = test_list == TEST_LIST_ONE || (test_list == TEST_LIST_ONCE && test_listings == 1U);
	if (!listed || info->pid >= TEST_LISTED_PID) {
		errno = ENOENT;
		return -1;
	}
	info->pid = TEST_LISTED_PID;
	info->uid = (uint32_t)getuid();
	info->state = 1U;

	/* Succeeded: one process is left. */
	return 0;
}

/* The functions of sessiond's other files, as little as the loop needs. */

volatile sig_atomic_t sessiond_stopping;
int sessiond_power_started;

long long
sessiond_milliseconds(
	void)
{
	return test_clock();
}

void
sessiond_log(
	const char *format,
	...)
{
	char line[TEST_LINE];
	va_list arguments;
	int match;

	/* The line, kept and shown. */
	va_start(arguments, format);
	(void)vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	printf("    %s\n", line);
	fflush(stdout);
	if (test_line_count < TEST_LINES) {
		(void)snprintf(test_lines[test_line_count], TEST_LINE, "%s", line);
		test_line_count++;
	}

	/* The sweep is between the session's end and the line that says it is over. */
	match = strncmp(line, "SESSIOND SESSION end ", 21);
	if (match == 0)
		test_sweeping = 1;
	match = strncmp(line, "SESSIOND SESSION swept", 22);
	if (match == 0)
		test_sweeping = 0;
}

int
sessiond_read_request(
	int descriptor,
	char *line,
	size_t size,
	int timeout_ms,
	struct sessiond_fds *fds,
	int *cut)
{
	int got;

	/* The sessions of this test send no descriptors. */
	memset(fds, 0, sizeof(*fds));
	*cut = 0;
	got = sessiond_read_line(descriptor, line, size, timeout_ms);
	return got;
}

void
sessiond_fds_close(
	struct sessiond_fds *fds)
{
	fds->count = 0;
}

/* The greeter a Log Out starts: a seat socket that holds the seat, with one request on it. */
int
sessiond_greeter_prepare(
	struct sessiond *daemon)
{
	ssize_t written;
	int own;
	int child;
	int error;

	/* Noted, for how long the hand-over takes. */
	test_seen.prepares++;
	test_seen.prepared_ms = test_clock();

	/* The socket, held, with the greeter's end kept by the test. */
	error = sessiond_seat_socket(&own, &child);
	if (error != 0)
		return error;
	sessiond_seat_hold(own, 1);
	written = write(child, "OPEN event9999\n", 15U);
	if (written != 15)
		return EIO;
	test_seat_end = child;

	/* A process ID that is never signalled. */
	daemon->greeter_pid = 4;
	daemon->greeter_socket = -1;
	return 0;
}

void
sessiond_greeter_go(
	struct sessiond *daemon)
{
	(void)daemon;
	test_seen.go_ms = test_clock();
}

void
sessiond_greeter_release(
	struct sessiond *daemon)
{
	(void)daemon;
}

void
sessiond_greeter_finish(
	struct sessiond *daemon)
{
	daemon->greeter_pid = 0;
	daemon->greeter_socket = -1;
}

void
sessiond_greeter_leave(
	struct sessiond *daemon)
{
	daemon->greeter_pid = 0;
	daemon->greeter_socket = -1;
}

void
sessiond_greeter_left_tick(
	struct sessiond *daemon)
{
	(void)daemon;
}

void
sessiond_greeter_left_finish(
	struct sessiond *daemon)
{
	(void)daemon;
}

void
sessiond_desktop_shown(
	void)
{
}

void
sessiond_login_gone(
	const struct sessiond *daemon)
{
	(void)daemon;
}

int
sessiond_stop_fd(
	void)
{
	return test_stop_pipe[0];
}

int
session_runtime_prepare(
	const char *root,
	uid_t uid,
	gid_t gid,
	char *directory,
	size_t size,
	const char **step)
{
	(void)root;
	(void)uid;
	(void)gid;
	(void)step;

	/* The scenario's directory is the working one: sessiond keeps only short runtime paths. */
	(void)snprintf(directory, size, ".");
	return 0;
}

void
sessiond_exchange_init(
	struct sessiond_exchange *exchange,
	int socket,
	const struct sessiond_account *owner,
	struct sessiond_account *login)
{
	(void)socket;
	(void)owner;
	(void)login;
	memset(exchange, 0, sizeof(*exchange));
}

int
sessiond_exchange_line(
	struct sessiond_exchange *exchange,
	char *line)
{
	(void)exchange;
	(void)line;
	return 0;
}

void
sessiond_exchange_tick(
	struct sessiond_exchange *exchange)
{
	(void)exchange;
}

int
sessiond_exchange_fd(
	const struct sessiond_exchange *exchange)
{
	(void)exchange;
	return -1;
}

int
sessiond_exchange_busy(
	const struct sessiond_exchange *exchange)
{
	(void)exchange;
	return 0;
}

void
sessiond_exchange_stop(
	struct sessiond_exchange *exchange)
{
	(void)exchange;
}

void
sessiond_confirm_init(
	struct sessiond_confirm *confirm,
	int socket,
	const struct sessiond_account *owner)
{
	(void)socket;
	(void)owner;
	memset(confirm, 0, sizeof(*confirm));
}

int
sessiond_confirm_take(
	struct sessiond_confirm *confirm,
	char *line,
	int locked)
{
	(void)confirm;
	(void)line;
	(void)locked;
	return 0;
}

void
sessiond_confirm_tick(
	struct sessiond_confirm *confirm)
{
	(void)confirm;
}

int
sessiond_confirm_fd(
	const struct sessiond_confirm *confirm)
{
	(void)confirm;
	return -1;
}

int
sessiond_confirm_busy(
	const struct sessiond_confirm *confirm)
{
	(void)confirm;
	return 0;
}

void
sessiond_confirm_cancel(
	struct sessiond_confirm *confirm)
{
	(void)confirm;
}

void
sessiond_confirm_stop(
	struct sessiond_confirm *confirm)
{
	(void)confirm;
}

void
sessiond_admin_begin(
	int control,
	const struct sessiond_account *account,
	int locked)
{
	(void)control;
	(void)account;
	(void)locked;
}

int
sessiond_admin_secret(
	int control,
	char *line)
{
	(void)control;
	(void)line;
	return 0;
}

void
sessiond_admin_request(
	int control,
	const char *arguments,
	int cut,
	struct sessiond_fds *fds)
{
	(void)control;
	(void)arguments;
	(void)cut;
	(void)fds;
}

void
sessiond_admin_lock(
	int control,
	int locked)
{
	(void)control;
	(void)locked;
}

void
sessiond_admin_tick(
	void)
{
}

void
sessiond_admin_end(
	int control)
{
	(void)control;
}

int
sessiond_sleep_fd(
	void)
{
	return -1;
}

void
sessiond_sleep_collect(
	void)
{
}

void
sessiond_sleep_forget(
	int control)
{
	(void)control;
}

void
sessiond_recent_forget(
	void)
{
}

void
sessiond_service(
	const struct sessiond_account *account,
	int control,
	const char *arguments)
{
	(void)account;
	(void)control;
	(void)arguments;
}

void
sessiond_rdp_user(
	const struct sessiond_account *account,
	int control,
	const char *arguments)
{
	(void)account;
	(void)control;
	(void)arguments;
}

void
sessiond_power_account(
	struct sessiond_account *account)
{
	(void)account;
}

void
sessiond_power_session(
	struct sessiond_account *account,
	int control,
	const char *what)
{
	(void)account;
	(void)control;
	(void)what;
}

/* The monotonic clock in milliseconds. */
static long long
test_clock(
	void)
{
	struct timespec now;
	int error;

	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		return 0;

	return (long long)now.tv_sec * 1000LL + (long long)(now.tv_nsec / 1000000L);
}

static void
test_check(
	int condition,
	const char *name,
	const char *what)
{
	if (!condition) {
		printf("FAIL %s: %s\n", name, what);
		test_failures++;
	}
}

/* The first line logged that holds a text, NULL for none. */
static const char *
test_first_logged(
	const char *part)
{
	unsigned index;

	for (index = 0U; index < test_line_count; index++) {
		if (strstr(test_lines[index], part) != NULL)
			return test_lines[index];
	}
	return NULL;
}

/* Tells whether a line sessiond logged holds the words. */
static int
test_logged(
	const char *part)
{
	unsigned index;
	const char *found;

	for (index = 0U; index < test_line_count; index++) {
		found = strstr(test_lines[index], part);
		if (found != NULL)
			return 1;
	}

	return 0;
}

/*
 * Watches the greeter's end of the seat socket for the answer, and ends a
 * scenario that does not end.
 */
static void *
test_watch(
	void *argument)
{
	struct pollfd entry;
	struct timespec span;
	long long started;
	long long now_ms;
	char answer[64];
	ssize_t count;
	unsigned index;
	pid_t session;
	int ready;
	int probe;

	(void)argument;
	started = test_clock();
	span.tv_sec = 0;
	span.tv_nsec = 5000000L;
	while (!test_done) {
		/* The answer, once. */
		if (test_seat_end >= 0 && !test_seen.answered) {
			entry.fd = test_seat_end;
			entry.events = POLLIN;
			entry.revents = 0;
			ready = poll(&entry, 1, 5);
			if (ready > 0) {
				count = read(test_seat_end, answer, sizeof(answer) - 1U);
				if (count > 0) {
					now_ms = test_clock();
					answer[count] = '\0';
					session = test_session;
					probe = 1;
					if (session > 1)
						probe = kill(-session, 0);
					test_seen.answered_ms = now_ms;
					test_seen.alive_at_answer = probe == 0;
					test_seen.answered = 1;
					printf("    answer at %lld ms: %s", now_ms - test_seen.prepared_ms, answer);
				}
			}
		} else {
			(void)nanosleep(&span, NULL);
		}

		/* sessiond is stopped once the session's script says it runs. */
		if (test_stop_wanted && !sessiond_stopping) {
			ready = access("running", F_OK);
			if (ready == 0) {
				test_stop_at = test_clock();
				sessiond_stopping = 1;
				count = write(test_stop_pipe[1], "s", 1U);
				(void)count;
			}
		}

		/* A scenario that does not end has its processes ended. */
		now_ms = test_clock();
		if (now_ms - started >= TEST_SCENARIO_MS && !test_done) {
			printf("FAIL did not end within %lld ms\n", TEST_SCENARIO_MS);
			test_failures++;
			session = test_session;
			if (session > 1)
				(void)test_real_send(-session, SIGKILL);
			for (index = 0U; index < test_sweeper_count; index++) {
				if (test_sweepers[index] > 1)
					(void)test_real_send(test_sweepers[index], SIGKILL);
			}
			started = now_ms;
		}
	}

	return NULL;
}

/* The session's script: ready, a Log Out, then what the scenario says. */
static void
test_write_script(
	const char *name,
	const char *body)
{
	char path[600];
	FILE *file;

	(void)snprintf(path, sizeof(path), "%s/%s.sh", test_directory, name);
	file = fopen(path, "w");
	if (file == NULL) {
		printf("FAIL no script %s\n", path);
		exit(2);
	}
	fprintf(file, "%s", body);
	(void)fclose(file);
}

/* Makes the fake input directory with its one node. */
static void
test_write_input_node(
	void)
{
	FILE *file;
	char path[600];

	/* The directory, then the node's name in it. */
	(void)snprintf(path, sizeof(path), "%s/input", test_directory);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/input/event0", test_directory);
	file = fopen(path, "w");
	if (file != NULL)
		(void)fclose(file);
}

/* Waits until no process is left in the session's group, within a limit. */
static int
test_group_gone(
	long long limit_ms)
{
	struct timespec span;
	long long deadline;
	pid_t session;
	int result;

	session = test_session;
	if (session <= 1)
		return 0;
	span.tv_sec = 0;
	span.tv_nsec = 20000000L;
	deadline = test_clock() + limit_ms;
	while (test_clock() < deadline) {
		result = kill(-session, 0);
		if (result != 0)
			return 1;
		(void)nanosleep(&span, NULL);
	}

	return 0;
}

/* The greeter's loop's part that answers the seat's requests, after the session ran. */
static void
test_answer_greeter(
	void)
{
	struct pollfd entry[SESSIOND_SEAT_SOCKETS];
	nfds_t sockets;
	long long deadline;
	int ready;

	deadline = test_clock() + 2000LL;
	while (!test_seen.answered && test_seat_end >= 0 && test_clock() < deadline) {
		sockets = sessiond_seat_poll_fill(entry, SESSIOND_SEAT_SOCKETS);
		ready = poll(entry, sockets, 20);
		if (ready > 0)
			sessiond_seat_poll_done(entry, sockets);
		(void)usleep(10000);
	}
}

/* Runs one scenario in a process of its own; reports its failures. */
static int
test_scenario(
	const char *name)
{
	static const char head[] =
	    "#!/bin/sh\n"
	    "%s"
	    "printf 'READY\\n' >&3\n"
	    "read line <&3 || exit 3\n"
	    "[ \"$line\" = GO ] || exit 4\n";
	static const char logout[] =
	    "printf 'LOGOUT\\n' >&3\n"
	    "read line <&3 || exit 5\n"
	    "[ \"$line\" = QUIT ] || exit 6\n";
	static const char wait_bounded[] =
	    "i=0\n"
	    "while [ $i -lt 350 ]; do sleep 0.1; i=$((i+1)); done\n";
	static struct sessiond daemon;
	static struct sessiond_account account;
	struct passwd *entry;
	pthread_t watcher;
	long long started;
	long long total;
	long long stopped_ms;
	char script[600];
	char body[4096];
	char head_text[512];
	char child_text[2048];
	const char *prefix;
	const char *child_part;
	const char *holder;
	int error;
	int gone;

	/* The person running the test is the session's user. */
	entry = getpwuid(getuid());
	if (entry == NULL) {
		printf("FAIL no user\n");
		return 1;
	}
	memset(&daemon, 0, sizeof(daemon));
	memset(&account, 0, sizeof(account));
	(void)snprintf(account.buffer, sizeof(account.buffer), "%s", entry->pw_name);
	account.passwd = *entry;
	account.passwd.pw_name = account.buffer;
	account.passwd.pw_dir = test_directory;

	/* The session that ignores SIGTERM does so from the start. */
	prefix = "";
	error = strcmp(name, "stubborn");
	if (error == 0 || strcmp(name, "stopdeaf") == 0)
		prefix = "trap '' TERM\n";
	(void)snprintf(head_text, sizeof(head_text), head, prefix);

	/* A child that ignores SIGTERM and stays, and the script waits until it does. */
	(void)snprintf(child_text, sizeof(child_text),
	    "(trap '' TERM; : > %s/trapped; %s) &\n"
	    "while [ ! -e %s/trapped ]; do sleep 0.02; done\n",
	    test_directory, "i=0; while [ $i -lt 250 ]; do sleep 0.1; i=$((i+1)); done", test_directory);

	/* What the scenario's session does after GO. */
	error = strcmp(name, "quick");
	if (error == 0)
		(void)snprintf(body, sizeof(body), "%s[ \"$(cat record 2>/dev/null)\" = \"$$ %u\" ] && : > record-ok\n%sprintf 'RELEASED\\n' >&3\nsleep 0.3\nexit 0\n", head_text, (unsigned)getuid(), logout);
	error = strcmp(name, "stubborn");
	if (error == 0)
		(void)snprintf(body, sizeof(body), "%s%sprintf 'RELEASED\\n' >&3\n%s", head_text, logout, wait_bounded);
	error = strcmp(name, "child");
	if (error == 0)
		(void)snprintf(body, sizeof(body), "%s%sprintf 'RELEASED\\n' >&3\n%sexit 0\n", head_text, logout, child_text);
	error = strcmp(name, "twice");
	if (error == 0)
		(void)snprintf(body, sizeof(body), "%s%sprintf 'RELEASED\\nLOGOUT\\n' >&3\nsleep 0.5\nexit 0\n", head_text, logout);
	error = strcmp(name, "chatter");
	if (error == 0)
		(void)snprintf(body, sizeof(body), "%s%si=0\nwhile [ $i -lt 70 ]; do printf 'NOISE\\n' >&3; sleep 0.1; i=$((i+1)); done\nexit 0\n", head_text, logout);
	error = strcmp(name, "crash");
	if (error == 0)
		(void)snprintf(body, sizeof(body), "%sexit 7\n", head_text);
	error = strcmp(name, "stopped");
	if (error == 0) {
		test_stop_first_sweeper = 1;
		(void)snprintf(body, sizeof(body), "%s%sprintf 'RELEASED\\n' >&3\n%sexit 0\n", head_text, logout, child_text);
	}
	error = strcmp(name, "nostart");
	if (error == 0) {
		/* Never READY: the socket is closed before a process that stays is started. */
		(void)snprintf(body, sizeof(body), "#!/bin/sh\nexec 3>&-\n%sexit 9\n", child_text);
	}
	error = strcmp(name, "left");
	if (error == 0) {
		test_report_left = 1;
		test_list = TEST_LIST_ONE;
		(void)snprintf(body, sizeof(body), "%s%sprintf 'RELEASED\\n' >&3\nexit 0\n", head_text, logout);
	}
	error = strcmp(name, "still");
	if (error == 0) {
		test_list = TEST_LIST_ONE;
		(void)snprintf(body, sizeof(body), "%s%sprintf 'RELEASED\\n' >&3\nexit 0\n", head_text, logout);
	}
	error = strcmp(name, "late");
	if (error == 0) {
		test_list = TEST_LIST_ONCE;
		(void)snprintf(body, sizeof(body), "%s%sprintf 'RELEASED\\n' >&3\nexit 0\n", head_text, logout);
	}
	error = strcmp(name, "unlisted");
	if (error == 0) {
		test_list = TEST_LIST_FAILS;
		(void)snprintf(body, sizeof(body), "%s%sprintf 'RELEASED\\n' >&3\nexit 0\n", head_text, logout);
	}
	/* The scenarios of a stop: the script says it runs, then waits (the stop's signal ends it, or not). */
	if (strncmp(name, "stop", 4) == 0 && strcmp(name, "stopped") != 0) {
		child_part = "";
		if (strcmp(name, "stopchild") == 0)
			child_part = child_text;
		if (strcmp(name, "stopleft") == 0)
			test_list = TEST_LIST_ONE;
		test_stop_wanted = 1;
		(void)snprintf(body, sizeof(body), "%s%s: > %s/running\n%s", head_text, child_part, test_directory, wait_bounded);
	}
	/* A sign-in from the login screen: it is still on the display when the session starts. */
	if (strcmp(name, "signed") == 0) {
		(void)snprintf(body, sizeof(body), "%s%sprintf 'RELEASED\\n' >&3\nexit 0\n", head_text, logout);
		daemon.greeter_pid = 4;
	}
	test_write_script(name, body);
	error = chdir(test_directory);
	if (error != 0) {
		printf("FAIL no directory %s\n", test_directory);
		return 1;
	}
	(void)snprintf(script, sizeof(script), "%s/%s.sh", test_directory, name);
	daemon.session = script;
	daemon.greeter_socket = -1;

	/* The fake input directory, with one node. */
	test_write_input_node();
	error = pipe(test_stop_pipe);
	if (error != 0) {
		printf("FAIL no stop pipe\n");
		return 1;
	}

	/* The run, watched. */
	(void)signal(SIGPIPE, SIG_IGN);
	error = pthread_create(&watcher, NULL, test_watch, NULL);
	if (error != 0) {
		printf("FAIL no watcher\n");
		return 1;
	}
	started = test_clock();
	stopped_ms = 0;
	(void)sessiond_session_run(&daemon, &account);
	total = test_clock() - started;

	/*
	 * A session that did not start: sessiond starts the next greeter only
	 * once the session's run has returned, so what is left of it must be
	 * gone by now, before that greeter asks for its input.
	 */
	error = strcmp(name, "nostart");
	if (error == 0) {
		int probe;

		probe = test_session > 1 ? kill(-test_session, 0) : 0;
		test_check(probe != 0, name, "no process of the session is left when the run returns");
		error = sessiond_greeter_prepare(&daemon);
		test_check(error == 0, name, "the next greeter asks for its input");
	}
	/* A stopped sessiond: how long the session's end took, then the devices go back as main does. */
	if (test_stop_wanted) {
		stopped_ms = test_clock() - test_stop_at;
		sessiond_seat_restore();
	}
	test_answer_greeter();

	/* No process of the session stays behind. */
	gone = test_group_gone(2000LL);
	test_done = 1;
	(void)pthread_join(watcher, NULL);
	test_check(gone, name, "no process of the session is left at the end");
	test_check(!test_shared->refused, name, "no kill was refused");
	test_seen.waited = test_logged("SEAT waiting=");
	printf("    %s: total %lld ms, hand-over %lld ms, answer %lld ms\n", name, total,
	    test_seen.go_ms != 0 ? test_seen.go_ms - test_seen.prepared_ms : 0LL,
	    test_seen.answered_ms - test_seen.prepared_ms);

	/* A stop: within init's grace, the nodes back to the console only when nothing is left. */
	if (test_stop_wanted) {
		printf("    %s: stop to end %lld ms, nodes given back %u\n", name, stopped_ms, test_console_nodes);
		test_check(test_logged("SEAT waiting=1"), name, "no more devices are opened");
		test_check(stopped_ms <= 4000, name, "over within 4 s of the stop");
		if (strcmp(name, "stopleft") == 0) {
			test_check(test_logged("gone=0"), name, "what is left is not confirmed gone");
			test_check(test_logged("input stays root's"), name, "the log says the nodes stay");
			test_check(test_console_nodes == 0U, name, "no node is given back to the console");
			test_check(test_listings == 2U, name, "one run is checked, and what is left is counted");
			return (int)test_failures;
		}
		test_check(test_logged("gone=1"), name, "the sweep confirms");
		test_check(test_console_nodes == 1U, name, "the node is given back to the console");
		test_check(!test_logged("input stays root's"), name, "nothing keeps the nodes");
		if (strcmp(name, "stopdeaf") == 0) {
			test_check(test_logged("stop kill"), name, "the session is killed");
			test_check(stopped_ms >= 2500, name, "after its time");
		} else {
			test_check(!test_logged("stop kill"), name, "the session is not killed");
			test_check(stopped_ms <= 1500, name, "over within 1.5 s of the stop");
		}
		return (int)test_failures;
	}

	/* The session is on record while it runs, with its leader and user, and no longer after it. */
	if (strcmp(name, "quick") == 0) {
		test_check(access("record-ok", F_OK) == 0, name, "the record names the session's leader and user");
		test_check(access("record", F_OK) != 0, name, "the record is gone after the session");
	}

	/*
	 * The session's devices are made its own only when no login screen was
	 * on the display as it started (the first holder named).
	 */
	holder = test_first_logged("SEAT holder ");
	if (strcmp(name, "signed") == 0)
		test_check(holder != NULL && strstr(holder, "alone=0") != NULL, name, "a session from the login screen reads side by side");
	else
		test_check(holder != NULL && strstr(holder, "alone=1") != NULL, name, "a session without a login screen is given its own");

	/* What each scenario must show. */
	error = strcmp(name, "crash");
	if (error == 0) {
		test_check(daemon.session_crashed == 1, name, "the session crashed");
		test_check(test_seen.prepares == 0, name, "no greeter is started by the session");
		test_check(!test_seen.waited, name, "the seat never waits");
		return (int)test_failures;
	}

	test_check(test_seen.prepares == 1, name, "one greeter is started");
	test_check(test_seen.answered, name, "the greeter's request is answered");
	test_check(!test_seen.alive_at_answer, name, "no process of the session is left at the answer");

	error = strcmp(name, "nostart");
	if (error == 0) {
		test_check(daemon.session_crashed == 1, name, "the session crashed");
		test_check(!test_seen.waited, name, "the seat never waits");
		test_check(test_logged("gone=1"), name, "the sweep confirms");
		test_check(total <= 5000, name, "over within 5 s");
	}

	error = strcmp(name, "quick");
	if (error == 0) {
		test_check(test_logged("gone=1"), name, "the sweep confirms");
		test_check(test_listings == 1U, name, "root counts once");
		test_check(test_seen.answered_ms - test_seen.prepared_ms <= 2000, name, "answered within 2 s");
		test_check(!test_shared->sweep_killed, name, "nothing is killed");
		test_check(!test_logged("leave kill"), name, "the session is not killed");
	}
	error = strcmp(name, "stubborn");
	if (error == 0)
		test_check(total >= 20000 && total <= 24000, name, "over in 20 to 24 s");
	error = strcmp(name, "child");
	if (error == 0)
		test_check(total <= 5000, name, "over within 5 s");
	error = strcmp(name, "chatter");
	if (error == 0) {
		total = test_seen.go_ms - test_seen.prepared_ms;
		test_check(total >= 5000 && total <= 6000, name, "the display is handed over after 5 to 6 s");
	}
	error = strcmp(name, "stopped");
	if (error == 0) {
		test_check(test_logged("sweep killed"), name, "the stopped sweep is killed");
		test_check(test_logged("swept at_ms=") && test_logged("gone=1"), name, "another sweep confirms");
		test_check(total >= 6000 && total <= 10000, name, "over in 6 to 10 s");
	}
	error = strcmp(name, "left");
	if (error == 0) {
		char expected[64];

		(void)snprintf(expected, sizeof(expected), "SESSIOND SESSION left uid=%u count=1", (unsigned)getuid());
		test_check(test_logged(expected), name, "what is left is logged, with the count");
		test_check(test_logged("gone=0"), name, "the sweep says it could not confirm");
		test_check(total >= 9000 && total <= 14000, name, "over in 9 to 14 s");
	}
	error = strcmp(name, "still");
	if (error == 0) {
		char expected[64];

		/* The child says that none is left each time, and root counts one each time. */
		(void)snprintf(expected, sizeof(expected), "SESSIOND SESSION left uid=%u count=1", (unsigned)getuid());
		test_check(test_logged("sweep not confirmed"), name, "the child's word alone is not taken");
		test_check(test_listings == 4U, name, "three runs are checked, and what is left is counted");
		test_check(test_shared->sweep_killed, name, "a later run kills at once");
		test_check(test_logged("gone=0"), name, "the sweep says it could not confirm");
		test_check(test_logged(expected), name, "what is left is logged, with the count");
		test_check(total <= 5000, name, "over within 5 s");
	}
	error = strcmp(name, "late");
	if (error == 0) {
		test_check(test_logged("sweep not confirmed"), name, "the first run is not confirmed");
		test_check(test_listings == 2U, name, "another run is checked");
		test_check(test_shared->sweep_killed, name, "that run kills at once");
		test_check(test_logged("gone=1"), name, "another run confirms");
		test_check(!test_logged("SESSION left "), name, "nothing is logged as left");
		test_check(total <= 5000, name, "over within 5 s");
	}
	error = strcmp(name, "unlisted");
	if (error == 0) {
		char expected[64];

		(void)snprintf(expected, sizeof(expected), "SESSIOND SESSION left uid=%u count=unknown", (unsigned)getuid());
		test_check(test_logged("gone=0"), name, "a list that cannot be read is not taken as none");
		test_check(test_logged(expected), name, "what is left is logged, with what is known of the count");
		test_check(total <= 5000, name, "over within 5 s");
	}

	return (int)test_failures;
}

/* Keeps what test_kill passed on, for the guard check. */
static int
test_record(
	pid_t target,
	int signal_number)
{
	(void)signal_number;
	test_recorded_target = target;
	test_recorded++;
	return 0;
}

/* Runs test_kill in a child that must end with the refusal, without sending. */
static int
test_refusal(
	pid_t session,
	pid_t pid)
{
	pid_t child;
	pid_t waited;
	int status;

	child = fork();
	if (child == 0) {
		test_session = session;
		test_sender = test_record;
		(void)test_kill(pid, 0);
		_exit(0);
	}
	if (child < 0)
		return 0;
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return 0;

	return WIFEXITED(status) && WEXITSTATUS(status) == TEST_REFUSED;
}

/*
 * Checks, with a sender that only writes down, what test_kill reads -1 as and
 * what it refuses.  Nothing is sent.
 */
static int
test_guard(
	void)
{
	const pid_t session = 4242;
	const pid_t sweeper = 4343;
	int refused;

	test_sender = test_record;
	test_session = session;
	test_sweepers[0] = sweeper;
	test_sweeper_count = 1U;

	/* -1 is read as the session's group. */
	(void)test_kill(-1, SIGKILL);
	test_check(test_recorded == 1U && test_recorded_target == -session, "guard", "-1 is the session's group");
	(void)test_kill(session, SIGKILL);
	test_check(test_recorded_target == session, "guard", "the session");
	(void)test_kill(-session, SIGTERM);
	test_check(test_recorded_target == -session, "guard", "the session's group");
	(void)test_kill(sweeper, SIGKILL);
	test_check(test_recorded_target == sweeper, "guard", "a sweep child");

	/* Without a session, with a session of 0 or 1, and for unknown processes, nothing is sent. */
	refused = test_refusal(0, -1);
	test_check(refused, "guard", "-1 without a session is refused");
	refused = test_refusal(1, -1);
	test_check(refused, "guard", "-1 with session 1 is refused");
	refused = test_refusal(0, 0);
	test_check(refused, "guard", "0 is refused");
	refused = test_refusal(session, getpid());
	test_check(refused, "guard", "an unknown process is refused");
	refused = test_refusal(session, -getpid());
	test_check(refused, "guard", "an unknown group is refused");
	refused = test_refusal(session, 1);
	test_check(refused, "guard", "init is refused");
	refused = test_refusal(session, 0);
	test_check(refused, "guard", "the test's own group is refused");

	return (int)test_failures;
}

/*
 *   test guard          the check of test_kill alone
 *   test NAME DIR       one scenario, in DIR/NAME
 */
int
main(
	int count,
	char **arguments)
{
	uid_t uid;
	int error;
	int failures;

	/* Root would let the session's user be another and the calls reach the host. */
	uid = geteuid();
	if (uid == 0) {
		printf("FAIL not to be run as root\n");
		return 2;
	}

	test_shared = mmap(NULL, sizeof(*test_shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (test_shared == MAP_FAILED) {
		printf("FAIL no shared memory\n");
		return 2;
	}
	memset(test_shared, 0, sizeof(*test_shared));

	if (count == 2 && strcmp(arguments[1], "guard") == 0) {
		failures = test_guard();
		printf("%s guard\n", failures == 0 ? "PASS" : "FAIL");
		return failures != 0;
	}
	if (count != 3) {
		printf("usage: test guard | test NAME DIR\n");
		return 2;
	}

	(void)snprintf(test_directory, sizeof(test_directory), "%s/%s", arguments[2], arguments[1]);
	error = mkdir(test_directory, 0700);
	if (error != 0 && errno != EEXIST) {
		printf("FAIL no directory %s\n", test_directory);
		return 2;
	}
	failures = test_scenario(arguments[1]);
	printf("%s %s\n", failures == 0 ? "PASS" : "FAIL", arguments[1]);
	return failures != 0;
}
