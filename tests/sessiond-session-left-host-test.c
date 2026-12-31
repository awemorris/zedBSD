/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the end of a session that a sessiond before left running
 * (sessiond_session_left, userland/desktop/sessiond/session.c): only the
 * recorded leader, while it still is that leader, is signalled; the user's
 * other processes are ended by the sweep; a record is kept for the next
 * sessiond only when this one is told to stop.
 *
 * The real session.c is included here.  Nothing the test runs reaches a
 * process of the host: kill only writes down what it was given, fork makes
 * no process (the child's side of a sweep is never run), and the list of
 * processes, the clock, the wait, the record's file and utmpx are the test's
 * own.
 *
 *   sh tests/sessiond-session-left-host-test.sh
 */

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>
#include <uapi/system.h>

#include "userland/base/service/service-config.h"

/* The most kills, processes and log lines a scenario keeps. */
#define TEST_KILLS		256U
#define TEST_PROCESSES		4U
#define TEST_LINES		64U
#define TEST_LINE		256U

/* The leader and the users the record and the list name. */
#define TEST_LEADER		500
#define TEST_USER		1001U
#define TEST_OTHER		1002U

/* The process a faked fork reports, and the one the sweep's count finds. */
#define TEST_SWEEPER		900

/* One process of the faked list. */
struct test_process {
	int32_t pid;
	int32_t session;
	int32_t group;
	uint32_t uid;
	int live;
};

/* One call of kill, and when it was made. */
struct test_call {
	pid_t pid;
	int signal_number;
	long long at_ms;
};

static struct test_process test_processes[TEST_PROCESSES];
static unsigned test_process_count;
static struct test_call test_calls[TEST_KILLS];
static unsigned test_call_count;
static char test_lines[TEST_LINES][TEST_LINE];
static unsigned test_line_count;
static long long test_time;
static unsigned test_forks;
static unsigned test_kept_closed;
static unsigned test_failures;
static char test_record[600];
static const char *test_name;

/* What a scenario asks: which signal ends the leader, when its user changes, when sessiond is told to stop, the sweep's result. */
static int test_ends_on;
static long long test_changes_at;
static long long test_stops_at;
static int test_sweep_status;

/* The utmpx records written: how many, and the last one's type and process. */
static unsigned test_records;
static int test_record_type;
static pid_t test_record_pid;

static int test_kill(pid_t pid, int signal_number);
static pid_t test_fork(void);
static pid_t test_waitpid(pid_t pid, int *status, int options);
static int test_open(const char *path, int flags, ...);
static int test_ioctl(int descriptor, unsigned long request, void *argument);
static int test_unlink(const char *path);
static int test_nanosleep(const struct timespec *span, struct timespec *rest);
static void test_syslog(int priority, const char *format, ...);
static struct utmpx *test_pututxline(const struct utmpx *record);
static int test_execv(const char *path, char *const *arguments);

/*
 * From here to the end of the included source, the calls that could reach
 * beyond the test are the test's own.  The test's script looks at the
 * preprocessed text between these two markers.
 */
int test_replaced_begin;
#define kill		test_kill
#define fork		test_fork
#define waitpid		test_waitpid
#define open		test_open
#define ioctl		test_ioctl
#define unlink		test_unlink
#define nanosleep	test_nanosleep
#define syslog		test_syslog
#define pututxline	test_pututxline
#define execv		test_execv
#include LEFT_SESSION_C
#undef kill
#undef fork
#undef waitpid
#undef open
#undef ioctl
#undef unlink
#undef nanosleep
#undef syslog
#undef pututxline
#undef execv
int test_replaced_end;

volatile sig_atomic_t sessiond_stopping;

void
sessiond_log(
	const char *format,
	...)
{
	va_list arguments;

	if (test_line_count >= TEST_LINES)
		return;
	va_start(arguments, format);
	(void)vsnprintf(test_lines[test_line_count], TEST_LINE, format, arguments);
	va_end(arguments);
	test_line_count++;
}

long long
sessiond_milliseconds(
	void)
{
	return test_time;
}

void
sessiond_seat_keep_closed(
	void)
{
	test_kept_closed++;
}

/* Writes down the signal; a leader the scenario ends on it leaves the list. */
static int
test_kill(
	pid_t pid,
	int signal_number)
{
	unsigned index;

	if (test_call_count < TEST_KILLS) {
		test_calls[test_call_count].pid = pid;
		test_calls[test_call_count].signal_number = signal_number;
		test_calls[test_call_count].at_ms = test_time;
		test_call_count++;
	}
	if (signal_number != 0 && signal_number == test_ends_on && pid == TEST_LEADER) {
		for (index = 0U; index < test_process_count; index++) {
			if (test_processes[index].pid == TEST_LEADER)
				test_processes[index].live = 0;
		}
	}
	errno = ESRCH;
	return -1;
}

static pid_t
test_fork(
	void)
{
	test_forks++;
	return TEST_SWEEPER;
}

static pid_t
test_waitpid(
	pid_t pid,
	int *status,
	int options)
{
	(void)options;
	*status = test_sweep_status << 8;
	return pid;
}

/* The record is the test's file; the list of processes is not the host's. */
static int
test_open(
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;

	if (strcmp(path, "/dev/system") == 0)
		return open("/dev/null", O_RDONLY | O_CLOEXEC);
	if (strcmp(path, KERN_SESSION_RUNNING) != 0) {
		printf("FAIL %s: opened %s\n", test_name, path);
		exit(1);
	}
	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = va_arg(arguments, mode_t);
		va_end(arguments);
	}
	return open(test_record, flags, mode);
}

/* The process after the one named, as the kernel lists them. */
static int
test_ioctl(
	int descriptor,
	unsigned long request,
	void *argument)
{
	struct process_info *info;
	const struct test_process *found;
	unsigned index;

	(void)descriptor;
	if (request != KERN_SYSTEM_GET_PROCESS) {
		errno = ENOTTY;
		return -1;
	}
	info = argument;
	found = NULL;
	for (index = 0U; index < test_process_count; index++) {
		if (!test_processes[index].live || test_processes[index].pid <= info->pid)
			continue;
		if (found == NULL || test_processes[index].pid < found->pid)
			found = &test_processes[index];
	}
	if (found == NULL) {
		errno = ENOENT;
		return -1;
	}
	memset(info, 0, sizeof(*info));
	info->pid = found->pid;
	info->session = found->session;
	info->process_group = found->group;
	info->uid = found->uid;
	if (test_changes_at != 0 && test_time >= test_changes_at && found->pid == TEST_LEADER)
		info->uid = TEST_OTHER;
	return 0;
}

static int
test_unlink(
	const char *path)
{
	if (strcmp(path, KERN_SESSION_RUNNING) != 0) {
		printf("FAIL %s: removed %s\n", test_name, path);
		exit(1);
	}
	return unlink(test_record);
}

/* The wait passes at once; the clock moves by it, and a stop arrives when its time has come. */
static int
test_nanosleep(
	const struct timespec *span,
	struct timespec *rest)
{
	(void)rest;
	test_time += (long long)span->tv_sec * 1000LL + span->tv_nsec / 1000000L;
	if (test_stops_at != 0 && test_time >= test_stops_at)
		sessiond_stopping = 1;
	return 0;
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

static struct utmpx *
test_pututxline(
	const struct utmpx *record)
{
	test_records++;
	test_record_type = record->ut_type;
	test_record_pid = record->ut_pid;
	return (struct utmpx *)record;
}

/* The command to networkd is run in a child, which the fake fork never makes. */
static int
test_execv(
	const char *path,
	char *const *arguments)
{
	(void)arguments;
	printf("FAIL %s: ran %s\n", test_name, path);
	exit(1);
}

static void
test_check(
	int condition,
	const char *what)
{
	if (condition) {
		printf("  ok %s: %s\n", test_name, what);
		return;
	}
	printf("  NG %s: %s\n", test_name, what);
	test_failures++;
}

static int
test_logged(
	const char *part)
{
	unsigned index;

	for (index = 0U; index < test_line_count; index++) {
		if (strstr(test_lines[index], part) != NULL)
			return 1;
	}
	return 0;
}

/* How many times a signal was given to a target, and when it first was (-1: never). */
static unsigned
test_sent(
	pid_t pid,
	int signal_number,
	long long *first_ms)
{
	unsigned index;
	unsigned count;

	count = 0U;
	if (first_ms != NULL)
		*first_ms = -1;
	for (index = 0U; index < test_call_count; index++) {
		if (test_calls[index].pid != pid || test_calls[index].signal_number != signal_number)
			continue;
		if (count == 0U && first_ms != NULL)
			*first_ms = test_calls[index].at_ms;
		count++;
	}
	return count;
}

static int
test_record_there(
	void)
{
	return access(test_record, F_OK) == 0;
}

/* A new scenario: the record's text (NULL: no record) and the leader as the list has it. */
static void
test_start(
	const char *name,
	const char *record,
	int32_t session,
	int32_t group,
	uint32_t uid,
	int live)
{
	FILE *file;

	test_name = name;
	test_call_count = 0U;
	test_line_count = 0U;
	test_time = 1000;
	test_forks = 0U;
	test_records = 0U;
	test_kept_closed = 0U;
	test_ends_on = SIGTERM;
	test_changes_at = 0;
	test_stops_at = 0;
	test_sweep_status = 0;
	sessiond_stopping = 0;
	test_process_count = 1U;
	test_processes[0].pid = TEST_LEADER;
	test_processes[0].session = session;
	test_processes[0].group = group;
	test_processes[0].uid = uid;
	test_processes[0].live = live;
	(void)unlink(test_record);
	if (record == NULL)
		return;
	file = fopen(test_record, "w");
	if (file == NULL) {
		printf("FAIL %s: no record\n", name);
		exit(2);
	}
	fputs(record, file);
	(void)fclose(file);
}

int
main(
	int count,
	char **arguments)
{
	struct session_sweep_state state;
	long long term_ms;
	long long kill_ms;
	static const char *const bad[] = { "abc\n", "1 1001\n", "0 1001\n", "-5 1001\n", "500\n", "500 1001", "500 -1\n", "500 1001 7\n" };
	unsigned index;
	char name[64];

	if (count != 2) {
		printf("usage: %s DIRECTORY\n", arguments[0]);
		return 2;
	}
	(void)snprintf(test_record, sizeof(test_record), "%s/record", arguments[1]);

	/* No record: nothing is done. */
	test_start("none", NULL, TEST_LEADER, TEST_LEADER, TEST_USER, 1);
	sessiond_session_left();
	test_check(test_call_count == 0U && test_forks == 0U && test_line_count == 0U, "nothing is sent or said");

	/* A record that is not two numbers with a leader above 1 is removed, and nothing is sent. */
	for (index = 0U; index < sizeof(bad) / sizeof(bad[0]); index++) {
		(void)snprintf(name, sizeof(name), "bad-%u", index);
		test_start(name, bad[index], TEST_LEADER, TEST_LEADER, TEST_USER, 1);
		sessiond_session_left();
		test_check(test_call_count == 0U && test_forks == 0U, "nothing is sent");
		test_check(test_logged("record bad") && !test_record_there(), "the record is said bad and removed");
	}

	/* The leader, ending on SIGTERM. */
	test_start("leader", "500 1001\n", TEST_LEADER, TEST_LEADER, TEST_USER, 1);
	sessiond_session_left();
	test_check(test_sent(-TEST_LEADER, SIGTERM, NULL) == 1U && test_sent(TEST_LEADER, SIGTERM, NULL) == 1U, "the group and the leader are asked");
	test_check(test_sent(TEST_LEADER, SIGKILL, NULL) == 0U, "nothing is killed");
	test_check(test_forks == 2U && test_logged("leader=1 ended=1"), "the user's processes are swept, and all is gone");
	test_check(test_logged("NETWORK session close uid=1001") && test_records == 1U && test_record_type == DEAD_PROCESS && test_record_pid == TEST_LEADER,
	    "the session is recorded as ended and networkd told so");
	test_check(test_kept_closed == 0U && !test_record_there(), "the record is removed");

	/* A leader that stays: killed after its time, not before. */
	test_start("stubborn", "500 1001\n", TEST_LEADER, TEST_LEADER, TEST_USER, 1);
	test_ends_on = SIGKILL;
	sessiond_session_left();
	(void)test_sent(TEST_LEADER, SIGTERM, &term_ms);
	(void)test_sent(TEST_LEADER, SIGKILL, &kill_ms);
	test_check(test_sent(-TEST_LEADER, SIGKILL, NULL) == 1U && kill_ms >= 0, "the group and the leader are killed");
	test_check(kill_ms - term_ms >= 20000 && kill_ms - term_ms <= 20100, "20 s after they were asked");
	test_check(test_logged("leader=1 ended=1") && !test_record_there(), "all is gone and the record removed");

	/* A leader that never goes: given up 3 s after the kill, the nodes kept. */
	test_start("undead", "500 1001\n", TEST_LEADER, TEST_LEADER, TEST_USER, 1);
	test_ends_on = 0;
	sessiond_session_left();
	test_check(test_time >= 24000 && test_time <= 24200, "given up after 23 s");
	test_check(test_logged("ended=0") && test_kept_closed == 1U && !test_record_there(), "said not ended, the nodes kept");

	/* A process of another user, session or group under the leader's ID: nothing is sent to it. */
	for (index = 0U; index < 3U; index++) {
		(void)snprintf(name, sizeof(name), "stranger-%u", index);
		test_start(name, "500 1001\n", index == 1U ? 499 : TEST_LEADER, index == 2U ? 499 : TEST_LEADER, index == 0U ? TEST_OTHER : TEST_USER, 1);
		sessiond_session_left();
		test_check(test_call_count == 0U, "neither the process nor its group is signalled");
		test_check(test_forks >= 2U && test_logged("leader=0") && !test_record_there(), "the user's processes are swept");
	}

	/* The leader has gone already: only the sweep. */
	test_start("gone", "500 1001\n", TEST_LEADER, TEST_LEADER, TEST_USER, 0);
	sessiond_session_left();
	test_check(test_call_count == 0U && test_forks == 2U, "only the sweep and the word to networkd");
	test_check(test_logged("leader=0 ended=1") && !test_record_there(), "all is gone");

	/* Root's session: its leader is ended, root's other processes are not swept. */
	test_start("root", "500 0\n", TEST_LEADER, TEST_LEADER, 0U, 1);
	sessiond_session_left();
	test_check(test_sent(TEST_LEADER, SIGTERM, NULL) == 1U && test_forks == 1U, "no sweep of root's processes, the word to networkd only");
	test_check(!test_record_there(), "the record is removed");

	/* The leader's user changes while it is waited for: no KILL reaches it. */
	test_start("changes", "500 1001\n", TEST_LEADER, TEST_LEADER, TEST_USER, 1);
	test_ends_on = 0;
	test_changes_at = 2000;
	sessiond_session_left();
	test_check(test_sent(TEST_LEADER, SIGKILL, NULL) == 0U && test_sent(-TEST_LEADER, SIGKILL, NULL) == 0U, "no KILL is sent");

	/* sessiond told to stop while it waits: no KILL, the record left for the next one. */
	test_start("stopping", "500 1001\n", TEST_LEADER, TEST_LEADER, TEST_USER, 1);
	test_ends_on = 0;
	test_stops_at = 1500;
	sessiond_session_left();
	test_check(test_time <= 1600 && test_sent(TEST_LEADER, SIGKILL, NULL) == 0U && test_forks == 0U, "the wait ends at once");
	test_check(test_record_there() && test_kept_closed == 1U, "the record stays and the nodes are kept");
	test_check(test_records == 0U && !test_logged("NETWORK session close"), "the session is not said ended");

	/* A sweep that cannot say that none is left. */
	test_start("unswept", "500 1001\n", TEST_LEADER, TEST_LEADER, TEST_USER, 1);
	test_sweep_status = 1;
	sessiond_session_left();
	test_check(test_forks == 4U && test_logged("ended=0"), "three runs, and said not ended");
	test_check(test_kept_closed == 1U && test_logged("SESSION left uid=1001"), "what is left is written down, the nodes kept");

	/* The child of a sweep without a group looks at no group (kill(0, ...) would be its own). */
	test_start("no-group", NULL, TEST_LEADER, TEST_LEADER, TEST_USER, 1);
	state.leader = 0;
	(void)session_sweep_remains(&state);
	test_check(test_call_count == 1U && test_calls[0].pid == -1 && test_calls[0].signal_number == 0, "only the user's processes are looked for");

	printf("%u failures\n", test_failures);
	return test_failures == 0U ? 0 : 1;
}
