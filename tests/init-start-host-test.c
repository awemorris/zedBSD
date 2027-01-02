/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what init does with a halt, power-off or reboot asked for
 * while it starts a service, with a service that never was ready, how it
 * asks the kernel to keep its messages off the console, and where the output
 * of a service goes:
 * userland/base/init/main.c, unchanged.
 *
 * Every call of main.c that would act on the host is replaced by a mock, and
 * init's own main is never run.  The time is pretended: a wait of main.c moves
 * it on, and what is planned for a moment (a signal, a request, a readiness
 * record, the end of a process) happens when it is reached.  It is built and
 * checked by tests/init-power-host-test.sh, which refuses to run an object
 * that still refers to a call that acts on the host.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <uapi/system.h>
#include <uapi/thermal.h>

/* The most calls, processes and plans of one kind a case has. */
#define RECORD_MAX 32

/* The descriptors the mocks give; no real descriptor has them. */
#define SYSTEM_DESCRIPTOR 1000
#define NOTIFY_READ_DESCRIPTOR 1001
#define NOTIFY_WRITE_DESCRIPTOR 1002
#define LISTENER_DESCRIPTOR 1003
#define NULL_DESCRIPTOR 1004

/*
 * The process ids of the pretend services.  They are above the largest id a
 * process can have, so they name no process even if a mock were lost.
 */
#define FIRST_PID 2000000001

/* The wait status of a process that exited with 1. */
#define EXITED_ONE 0x100

/* A moment that never comes. */
#define NEVER UINT64_MAX

/* The longest pretended time of a case, in milliseconds: past it init hangs. */
#define CASE_LIMIT_MS 1000000U

/* Writes the verdict of one check. */
#define CHECK(condition, text) \
	do { \
		if (!(condition)) { \
			printf("FAIL: %s (line %d)\n", (text), __LINE__); \
			failures++; \
		} \
	} while (0)

/* Runs one step of init that must come back; a wait without an end is a failed check. */
#define RUN(step, text) \
	do { \
		if (setjmp(hung_here) == 0) { \
			step; \
		} else { \
			printf("FAIL: %s: init does not come back (line %d)\n", (text), __LINE__); \
			failures++; \
		} \
	} while (0)

/* A signal handler, as signal() takes and returns it. */
typedef void (*test_handler)(int);

/* What is planned for a moment. */
enum plan_kind {
	PLAN_SIGNAL,
	PLAN_REQUEST
};

/* One planned event: a signal to init, or a request on its control socket. */
struct plan {
	uint64_t when;
	enum plan_kind kind;
	int signal_number;
	const char *request;
	int done;
};

/* One pretend process. */
struct process {
	pid_t pid;
	int status;
	uint64_t started_at;
	uint64_t ends_at;
	uint64_t term_takes;
	uint64_t kill_takes;
	int collected;
};

/* How many checks failed. */
static int failures;

/* Where a wait without an end, and the end of a shutdown, return to. */
static jmp_buf hung_here;
static jmp_buf paused_here;

/* The pretended time in milliseconds since the case began, and the host's clock at that moment. */
static uint64_t now_ms;
static uint64_t clock_base_ms;

/* What the case planned. */
static struct plan plans[RECORD_MAX];
static int plan_count;

/* The processes init started or the case gave it. */
static struct process processes[RECORD_MAX];
static int process_count;

/* How long the processes started next live on after SIGTERM and after SIGKILL; NEVER ignores the signal. */
static uint64_t next_term_takes;
static uint64_t next_kill_takes;

/* How long the processes started next live when nothing ends them. */
static uint64_t next_ends_after;

/* Set when the processes started next are gone before init looks for them. */
static int next_is_gone;

/* When the readiness record comes, what it says, and how much of it init has read. */
static uint64_t record_at;
static const char *record_text;
static size_t record_read;

/* When the desktop's mark of having taken the display is there from. */
static uint64_t shown_at;

/* When the service gives its end of the readiness pipe up without a record. */
static uint64_t record_closed_at;

/* The connections waiting for init, and the clients' ends of those made. */
static int waiting_clients[RECORD_MAX];
static int waiting_count;
static int client_ends[RECORD_MAX];
static int client_count;

/* The calls of kill, in order. */
static pid_t killed_pids[RECORD_MAX];
static int killed_signals[RECORD_MAX];
static int kill_count;

/* The other calls counted. */
static int fork_count;
static int notify_closed;
static int any_child_waits;
static int poweroff_count;
static int other_action_count;

/* The errors the case gives the opening of the system's device and the request about the console log (0 for none). */
static int system_open_errno;
static int console_log_errno;

/* The requests about the console log, the value of the last one, and the closes of the system's device. */
static int console_log_count;
static uint32_t console_log_value;
static int system_closed;

/* Where the program a pretend child runs returns to, and whether the next fork gives the child. */
static jmp_buf program_runs;
static int next_fork_is_child;

/* The errno an open of /dev/null fails with, or 0. */
static int null_open_errno;

/* What the child's standard streams stand for (-1: still init's own), and whether the spare descriptor was closed. */
static int child_streams[3];
static int null_closed;

static uint64_t host_clock_ms(void);
static void advance(uint64_t milliseconds, int signal_ends_it);
static void take_plan(struct plan *plan);
static void connect_client(const char *request);
static struct process *process_of(pid_t pid);
static int test_kill(pid_t pid, int number);
static int test_open(const char *path, int flags, ...);
static int test_ioctl(int descriptor, unsigned long request, ...);
static int test_close(int descriptor);
static void test_sync(void);
static unsigned test_sleep(unsigned seconds);
static int test_usleep(useconds_t microseconds);
static int test_poll(struct pollfd *descriptors, nfds_t count, int milliseconds);
static int test_clock_gettime(clockid_t clock, struct timespec *result);
static int test_pause(void);
static pid_t test_waitpid(pid_t pid, int *status, int options);
static pid_t test_fork(void);
static int test_execv(const char *path, char *const arguments[]);
static int test_dup2(int from, int to);
static int test_pipe2(int descriptors[2], int flags);
static ssize_t test_read(int descriptor, void *buffer, size_t size);
static int test_accept4(int descriptor, struct sockaddr *address, socklen_t *length, int flags);
static test_handler test_signal(int number, test_handler handler);
static int test_unlink(const char *path);
static int test_access(const char *path, int mode);
static int test_mkdir(const char *path, mode_t mode);
static void reset(void);
static struct service *add_service(const char *name, int notify);
static pid_t add_running(struct service *service);
static void plan_signal(uint64_t when, int number);
static void plan_request(uint64_t when, const char *request);
static int answer_has(int client, const char *text);
static void run_console_log(char *text, size_t size);
static void case_console_log(void);
static int run_service_program(struct service *service);
static void case_service_output(void);
static void run_ready_notice(const char *name, uint64_t ready_at, char *text, size_t size);
static void case_ready_notice(void);
static void case_slow_ready(void);
static void case_ready_timeout(void);
static void case_ready_signal(void);
static void case_ready_emergency(void);
static void case_ready_request(void);
static void case_ready_serves(void);
static void case_ready_beside_action(void);
static void case_ready_ended_beside_action(void);
static void case_round_stops(void);
static void case_abandoned_is_stopped(void);
static void case_reap_restarts(void);
static int run_ends(struct service *service, int ends, uint64_t lives, int status);
static void case_quick_ends(void);
static void case_reap_after_action(void);
static void case_reap_signal_in_pause(void);
static void case_reap_request_in_pause(void);
static void case_replaced(void);
static void case_start_refused(void);
static void case_unready_ignores_term(void);
static void case_unready_slow_to_stop(void);
static void case_unready_stuck(void);
static void case_unready_then_action(void);
static void case_unready_then_request(void);
static void case_unready_beside_other(void);
static void case_oneshot_has_no_limit(void);
static void case_unready_left_behind(void);
static void case_ready_holds(void);
static void case_ready_stops_accepting(void);
static void case_unready_already_gone(void);
static struct service *add_slow_to_stop(void);
static struct service *add_greeter_and_getty(struct service **getty);
static void case_stop_beside_greeter(void);
static void case_stop_beside_restart(void);
static void case_stop_beside_then_stop(void);
static void case_restart_beside_end(void);
static void case_stop_beside_action(void);
static void case_stop_beside_start_fails(void);
static void case_end_mark_on_running(void);
static void case_held_start_of_running(void);
static void case_held_start_done(void);
static void case_held_start_ended(void);
static void case_held_start_after_action(void);
static void case_held_stop_after_up(void);
static void case_desktop_wait_stop(void);
static void case_stop_beside_failure(void);
static void case_stop_beside_success(void);
static void case_stop_beside_disabled(void);
static struct service *add_desktop_wait_stop(struct service **getty);
static void case_desktop_shown_greeter(void);
static void case_desktop_shown_restart(void);
static void case_desktop_shown_requires(void);
static void case_last_round(void);
static void case_last_replaced(void);
static void case_rcconf_broken(void);
static void case_rcconf_defaults_broken(void);

/* Reads the host's monotonic clock, which the control socket's own waits use. */
static uint64_t
host_clock_ms(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Moves the pretended time on, and lets what was planned happen on the way. */
static void
advance(
	uint64_t milliseconds,
	int signal_ends_it)
{
	struct plan *next;
	uint64_t end;
	int index;

	end = now_ms + milliseconds;

	/* Takes the plans that come due, the earliest first. */
	for (;;) {
		next = NULL;
		for (index = 0; index < plan_count; index++) {
			if (plans[index].done || plans[index].when > end)
				continue;
			if (next == NULL || plans[index].when < next->when)
				next = &plans[index];
		}

		/* Nothing more is due: the whole wait passes. */
		if (next == NULL)
			break;

		/* The event happens at its moment, and a signal ends the wait it came in. */
		if (next->when > now_ms)
			now_ms = next->when;
		take_plan(next);
		if (next->kind == PLAN_SIGNAL && signal_ends_it)
			return;
	}

	now_ms = end;

	/* A case never needs this long. */
	if (now_ms > CASE_LIMIT_MS)
		longjmp(hung_here, 1);
}

/* Lets one planned event happen; the signal's handler is defined with init's source below. */
static void deliver(int number);
static void
take_plan(
	struct plan *plan)
{
	plan->done = 1;
	if (plan->kind == PLAN_SIGNAL)
		deliver(plan->signal_number);
	else
		connect_client(plan->request);
}

/* Makes a connection that already carries its whole request. */
static void
connect_client(
	const char *request)
{
	int ends[2];
	int error;

	/* A pair of sockets stands for the connection. */
	error = socketpair(AF_UNIX, SOCK_STREAM, 0, ends);
	if (error != 0) {
		printf("FAIL: socketpair\n");
		failures++;
		return;
	}

	/* The client writes its request and closes its sending side. */
	(void)write(ends[1], request, strlen(request));
	(void)shutdown(ends[1], SHUT_WR);
	waiting_clients[waiting_count] = ends[0];
	waiting_count++;
	client_ends[client_count] = ends[1];
	client_count++;
}

/* Finds a pretend process that is not collected yet. */
static struct process *
process_of(
	pid_t pid)
{
	int index;

	/* Looks through the processes of the case. */
	for (index = 0; index < process_count; index++) {
		if (processes[index].pid == pid && !processes[index].collected)
			return &processes[index];
	}

	/* No such process. */
	return NULL;
}

/* Records a kill and lets the pretend process end as the case planned. */
static int
test_kill(
	pid_t pid,
	int number)
{
	struct process *process;
	uint64_t takes;

	/* Keeps the calls that fit the record; all of them are counted. */
	if (kill_count < RECORD_MAX) {
		killed_pids[kill_count] = pid;
		killed_signals[kill_count] = number;
	}
	kill_count++;

	/* A signal to no process of the case fails as in the kernel. */
	process = process_of(pid);
	if (process == NULL) {
		errno = ESRCH;
		return -1;
	}

	/* The process ends after its time for the signal, unless it ends sooner by itself. */
	takes = NEVER;
	if (number == SIGTERM)
		takes = process->term_takes;
	else if (number == SIGKILL)
		takes = process->kill_takes;
	if (takes != NEVER && process->ends_at > now_ms + takes) {
		process->ends_at = now_ms + takes;
		process->status = number;
	}

	/* Succeeded: the signal counts as delivered. */
	return 0;
}

/* Opens the system's device alone. */
static int
test_open(
	const char *path,
	int flags,
	...)
{
	int differs;

	(void)flags;
	differs = strcmp(path, "/dev/null");
	if (differs == 0 && null_open_errno != 0) {
		errno = null_open_errno;
		return -1;
	}
	if (differs == 0)
		return NULL_DESCRIPTOR;
	differs = strcmp(path, "/dev/system");
	if (differs == 0 && system_open_errno != 0) {
		errno = system_open_errno;
		return -1;
	}
	if (differs == 0)
		return SYSTEM_DESCRIPTOR;
	errno = ENXIO;
	return -1;
}

/* Lists no process and records the actions asked of the system. */
static int
test_ioctl(
	int descriptor,
	unsigned long request,
	...)
{
	va_list arguments;
	const uint32_t *value;

	(void)descriptor;

	/* The request about the console log: counted with its value, and answered as the case says. */
	if (request == (unsigned long)KERN_SYSTEM_CONSOLE_LOG) {
		va_start(arguments, request);
		value = va_arg(arguments, const uint32_t *);
		va_end(arguments);
		console_log_value = *value;
		console_log_count++;
		if (console_log_errno != 0) {
			errno = console_log_errno;
			return -1;
		}
		return 0;
	}

	/* There is no process to list, so none is signalled. */
	if (request == (unsigned long)KERN_SYSTEM_GET_PROCESS) {
		errno = ENOENT;
		return -1;
	}

	/* Counts the power-off apart from any other action. */
	if (request == (unsigned long)KERN_SYSTEM_POWEROFF)
		poweroff_count++;
	else
		other_action_count++;

	/* Succeeded: the kernel took the action. */
	return 0;
}

/* Closes the connections, which are real, and counts the closes of the readiness pipe. */
static int
test_close(
	int descriptor)
{
	if (descriptor == NOTIFY_READ_DESCRIPTOR)
		notify_closed++;
	if (descriptor == SYSTEM_DESCRIPTOR)
		system_closed++;
	if (descriptor == NULL_DESCRIPTOR)
		null_closed++;
	if (descriptor >= SYSTEM_DESCRIPTOR)
		return 0;
	return close(descriptor);
}

/* Writes nothing out. */
static void
test_sync(
	void)
{
}

/* Passes the time; a signal ends the sleep. */
static unsigned
test_sleep(
	unsigned seconds)
{
	advance((uint64_t)seconds * 1000U, 1);
	return 0;
}

/* Passes the time; a signal ends the sleep. */
static int
test_usleep(
	useconds_t microseconds)
{
	advance((uint64_t)microseconds / 1000U, 1);
	return 0;
}

/* Passes the time, unless a connection waits; a signal ends the wait. */
static int
test_poll(
	struct pollfd *descriptors,
	nfds_t count,
	int milliseconds)
{
	(void)descriptors;
	(void)count;
	if (waiting_count > 0)
		return 1;
	advance((uint64_t)milliseconds, 1);
	return 0;
}

/* Tells the pretended time, on top of the host's clock at the start of the case. */
static int
test_clock_gettime(
	clockid_t clock,
	struct timespec *result)
{
	uint64_t milliseconds;

	(void)clock;
	milliseconds = clock_base_ms + now_ms;
	result->tv_sec = (time_t)(milliseconds / 1000U);
	result->tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	return 0;
}

/* Ends the shutdown under test, which would otherwise pause for ever. */
static int
test_pause(
	void)
{
	longjmp(paused_here, 1);
}

/* Collects a pretend process that has ended, or waits for its end. */
static pid_t
test_waitpid(
	pid_t pid,
	int *status,
	int options)
{
	struct process *process;
	int index;
	int alive;

	if (pid == -1)
		any_child_waits++;

	/* Looks until a process that was asked for has ended. */
	for (;;) {
		alive = 0;
		for (index = 0; index < process_count; index++) {
			process = &processes[index];
			if (process->collected || (pid != -1 && process->pid != pid))
				continue;
			if (process->ends_at <= now_ms) {
				process->collected = 1;
				*status = process->status;
				return process->pid;
			}
			alive = 1;
		}

		/* Without a process there is nothing to wait for. */
		if (!alive) {
			errno = ECHILD;
			return -1;
		}
		if ((options & WNOHANG) != 0)
			return 0;

		/* The time passes; a wait for a process that never ends runs into the case's limit. */
		advance(10U, 0);
	}
}

/* Starts a pretend process and gives its id to init. */
static pid_t
test_fork(
	void)
{
	struct process *process;

	process = &processes[process_count];
	process->pid = FIRST_PID + process_count;
	process->status = 0;
	process->started_at = now_ms;
	process->ends_at = NEVER;
	if (next_ends_after != NEVER)
		process->ends_at = now_ms + next_ends_after;
	process->term_takes = next_term_takes;
	process->kill_takes = next_kill_takes;
	process->collected = next_is_gone;
	process_count++;
	fork_count++;

	/* The child, in a case that follows it to its program. */
	if (next_fork_is_child) {
		next_fork_is_child = 0;
		return 0;
	}

	/* Succeeded: init is the parent. */
	return process->pid;
}

/* Starts no program: hands control back to the case that made the child. */
static int
test_execv(
	const char *path,
	char *const arguments[])
{
	(void)path;
	(void)arguments;

	/* A program is run only by the child of a case, which waits for it. */
	longjmp(program_runs, 1);
}

/* Records what a pretend child puts in the place of a standard stream. */
static int
test_dup2(
	int from,
	int to)
{
	if (to >= 0 && to < 3)
		child_streams[to] = from;
	return to;
}

/* Gives the pretend readiness pipe. */
static int
test_pipe2(
	int descriptors[2],
	int flags)
{
	(void)flags;
	descriptors[0] = NOTIFY_READ_DESCRIPTOR;
	descriptors[1] = NOTIFY_WRITE_DESCRIPTOR;
	return 0;
}

/* Reads the readiness record once its moment has come. */
static ssize_t
test_read(
	int descriptor,
	void *buffer,
	size_t size)
{
	size_t left;

	(void)descriptor;

	/* The record, as far as init has not read it. */
	if (record_at <= now_ms) {
		left = strlen(record_text) - record_read;
		if (left > size)
			left = size;
		if (left > 0) {
			memcpy(buffer, record_text + record_read, left);
			record_read += left;
			return (ssize_t)left;
		}
	}

	/* The end of the pipe, once the service gave its end up. */
	if (record_closed_at <= now_ms)
		return 0;

	/* Nothing to read yet. */
	errno = EAGAIN;
	return -1;
}

/* Takes the oldest connection that waits. */
static int
test_accept4(
	int descriptor,
	struct sockaddr *address,
	socklen_t *length,
	int flags)
{
	int client;

	(void)address;
	(void)length;
	(void)flags;

	/* Only the listener has connections. */
	if (descriptor != LISTENER_DESCRIPTOR) {
		errno = EBADF;
		return -1;
	}
	if (waiting_count == 0) {
		errno = EAGAIN;
		return -1;
	}

	/* The others move up. */
	client = waiting_clients[0];
	waiting_count--;
	memmove(&waiting_clients[0], &waiting_clients[1], (size_t)waiting_count * sizeof(waiting_clients[0]));
	return client;
}

/* Installs nothing. */
static test_handler
test_signal(
	int number,
	test_handler handler)
{
	(void)number;
	return handler;
}

/* Removes nothing. */
static int
test_unlink(
	const char *path)
{
	(void)path;
	errno = ENXIO;
	return -1;
}

/* Finds the mark of the desktop shown from its planned moment on. */
static int
test_access(
	const char *path,
	int mode)
{
	(void)path;
	(void)mode;
	if (shown_at <= now_ms)
		return 0;
	errno = ENOENT;
	return -1;
}

/* Makes nothing. */
static int
test_mkdir(
	const char *path,
	mode_t mode)
{
	(void)path;
	(void)mode;
	errno = ENXIO;
	return -1;
}

/*
 * The two configuration files init reads, which the cases of an unreadable
 * configuration choose among those of the tree.
 */
#include "userland/base/service/rcconf.h"
static const char *test_rcconf_path = "userland/base/etc/rc.conf";
static const char *test_defaults_path = "userland/base/etc/defaults/rc.conf";
static int test_load_system(struct rcconf_model *model);
#undef RCCONF_DEFAULTS_PATH
#define RCCONF_DEFAULTS_PATH test_defaults_path
#define rcconf_load_system test_load_system

#define kill test_kill
#define open test_open
#define ioctl test_ioctl
#define close test_close
#define sync test_sync
#define sleep test_sleep
#define usleep test_usleep
#define poll test_poll
#define clock_gettime test_clock_gettime
#define pause test_pause
#define waitpid test_waitpid
#define fork test_fork
#define execv test_execv
#define dup2 test_dup2
#define pipe2 test_pipe2
#define read test_read
#define accept4 test_accept4
#define access test_access
#define child_wake_reap test_child_wake_reap
#define child_wake_wait test_child_wake_wait
#define signal test_signal
#define unlink test_unlink
#define mkdir test_mkdir
#define main init_main

#ifndef INIT_MAIN_C
#define INIT_MAIN_C "userland/base/init/main.c"
#endif
#include INIT_MAIN_C

#undef main
#undef read
#undef dup2
#undef close

/* The boot parameters are not read by this test. */
int
sysctlbyname(
	const char *name,
	void *old_value,
	size_t *old_length,
	const void *new_value,
	size_t new_length)
{
	(void)name;
	(void)old_value;
	(void)old_length;
	(void)new_value;
	(void)new_length;
	return -1;
}

/*
 * Collects the pretend processes that have ended, as child-wake.c does with
 * the real ones: the others are given to the collector, and 1 says that the
 * one asked for is gone.  child-wake.c has its own test.
 */
int
child_wake_reap(
	pid_t target,
	child_wake_collect_fn collect,
	void *context)
{
	pid_t reaped;
	int status;
	int found;

	found = 0;

	/* Each process that has ended, the one asked for and the others alike. */
	for (;;) {
		status = 0;
		reaped = test_waitpid(-1, &status, WNOHANG);
		if (reaped < 0)
			return 1;
		if (reaped == 0)
			break;
		if (reaped == target) {
			found = 1;
			continue;
		}
		collect(reaped, status, context);
	}

	/* The one asked for was among them, or is gone already. */
	if (found)
		return 1;
	reaped = test_waitpid(target, &status, WNOHANG);
	if (reaped != 0)
		return 1;
	return 0;
}

/* Passes the time in a wait for the end of a process; a signal ends the wait. */
int
child_wake_wait(
	int listener,
	int milliseconds)
{
	(void)listener;
	advance((uint64_t)milliseconds, 1);
	return 0;
}

/* Nothing of this test is locked in memory. */
void
stay_resident(
	void)
{
}

/* The root is not checked by this test. */
void
root_check(
	void)
{
}

/* Gives a planned signal to init's own handler. */
static void
deliver(
	int number)
{
	signal_handler(number);
}

/* Puts init's state, the pretended time and the records back to their first values. */
static void
reset(
	void)
{
	int index;

	/* The connections of the case before. */
	for (index = 0; index < client_count; index++)
		(void)close(client_ends[index]);
	for (index = 0; index < waiting_count; index++)
		(void)close(waiting_clients[index]);
	client_count = 0;
	waiting_count = 0;

	/* Init's state. */
	system_open_errno = 0;
	console_log_errno = 0;
	console_log_count = 0;
	console_log_value = 0xffffffffU;
	system_closed = 0;
	next_fork_is_child = 0;
	null_open_errno = 0;
	null_closed = 0;
	for (index = 0; index < 3; index++)
		child_streams[index] = -1;
	action_requested = INIT_ACTION_NONE;
	reload_requested = 0;
	emergency_requested = 0;
	emergency_noted = 0;
	services_stopping = 0;
	service_count = 0;
	memset(services, 0, sizeof(services));
	deferred_count = 0;
	login_first = 0;
	last_round_begun = 0;
	control_listener = LISTENER_DESCRIPTOR;

	/* The pretended time and what is planned. */
	now_ms = 0;
	clock_base_ms = host_clock_ms();
	plan_count = 0;
	process_count = 0;
	memset(processes, 0, sizeof(processes));
	next_term_takes = 0;
	next_kill_takes = 0;
	next_ends_after = NEVER;
	next_is_gone = 0;
	record_at = NEVER;
	record_text = "READY\n";
	record_read = 0;
	record_closed_at = NEVER;
	shown_at = NEVER;

	/* The records. */
	kill_count = 0;
	fork_count = 0;
	notify_closed = 0;
	any_child_waits = 0;
	poweroff_count = 0;
	other_action_count = 0;
}

/* Adds an enabled service, with or without the readiness protocol. */
static struct service *
add_service(
	const char *name,
	int notify)
{
	struct service *service;

	service = &services[service_count];
	service_count++;
	strcpy(service->name, name);
	strcpy(service->command, "/no/such/program");
	service->type = SERVICE_DAEMON;
	service->state = SERVICE_STOPPED;
	service->enabled = 1;
	service->notify_fd3 = notify;
	service->notify_timeout = 10;
	return service;
}

/* Gives a service a process that runs. */
static pid_t
add_running(
	struct service *service)
{
	service->pid = test_fork();
	service->state = SERVICE_RUNNING;
	service->started_once = 1;
	fork_count = 0;
	return service->pid;
}

/* Plans a signal to init. */
static void
plan_signal(
	uint64_t when,
	int number)
{
	struct plan *plan;

	plan = &plans[plan_count];
	plan_count++;
	plan->when = when;
	plan->kind = PLAN_SIGNAL;
	plan->signal_number = number;
	plan->request = NULL;
	plan->done = 0;
}

/* Plans a request on init's control socket. */
static void
plan_request(
	uint64_t when,
	const char *request)
{
	struct plan *plan;

	plan = &plans[plan_count];
	plan_count++;
	plan->when = when;
	plan->kind = PLAN_REQUEST;
	plan->signal_number = 0;
	plan->request = request;
	plan->done = 0;
}

/* Reports whether init's answer to a client, as far as it came, holds the text. */
static int
answer_has(
	int client,
	const char *text)
{
	char answer[4096];
	ssize_t count;

	/* No such client was made. */
	if (client >= client_count)
		return 0;

	/* Reads what came without waiting for more. */
	count = recv(client_ends[client], answer, sizeof(answer) - 1U, MSG_DONTWAIT);
	if (count <= 0)
		return 0;
	answer[count] = '\0';
	if (strstr(answer, text) == NULL)
		return 0;

	/* The text is in the answer. */
	return 1;
}

/* A service that is slow to start, but within its time, is left alone. */
static void
case_slow_ready(
	void)
{
	struct service *service;
	int status;

	reset();
	service = add_service("slow", 1);
	service->notify_timeout = 300;
	record_at = 290000U;
	status = -2;
	RUN(status = spawn_service(service), "slow_ready");
	CHECK(status == 0, "slow_ready: started");
	CHECK(service->state == SERVICE_RUNNING, "slow_ready: running");
	CHECK(service->pid == FIRST_PID, "slow_ready: its process");
	CHECK(kill_count == 0, "slow_ready: no signal");
	CHECK(notify_closed == 1, "slow_ready: the pipe closed once");
}

/* A service that is never ready is ended after its time and not before. */
static void
case_ready_timeout(
	void)
{
	struct service *service;
	int status;
	int error;

	reset();
	service = add_service("silent", 1);
	status = -2;
	error = 0;
	RUN(status = spawn_service(service); error = errno, "ready_timeout");
	CHECK(status == -1, "ready_timeout: failed");
	CHECK(error == ETIMEDOUT, "ready_timeout: the reason");
	CHECK(now_ms >= 10000U, "ready_timeout: the whole time given");
	CHECK(now_ms < 11000U, "ready_timeout: no more than the time");
	CHECK(service->state == SERVICE_FAILED, "ready_timeout: failed state");
	CHECK(service->pid == 0, "ready_timeout: no process on record");
	CHECK(kill_count == 1 && killed_signals[0] == SIGTERM, "ready_timeout: one SIGTERM");
	CHECK(processes[0].collected, "ready_timeout: collected");
	CHECK(notify_closed == 1, "ready_timeout: the pipe closed once");
}

/* A signal that asks for the power ends the wait for the readiness. */
static void
case_ready_signal(
	void)
{
	struct service *service;
	int status;
	int error;

	reset();
	service = add_service("slow", 1);
	service->notify_timeout = 300;
	plan_signal(1000U, SIGUSR1);
	status = -2;
	error = 0;
	RUN(status = spawn_service(service); error = errno, "ready_signal");
	CHECK(status == -1, "ready_signal: not started");
	CHECK(error == ECANCELED, "ready_signal: the reason");
	CHECK(now_ms < 1200U, "ready_signal: at once");
	CHECK(action_requested == INIT_ACTION_POWEROFF, "ready_signal: power-off");

	/* The process stays on record for the shutdown to stop, and the pipe is given back. */
	CHECK(service->pid == FIRST_PID, "ready_signal: the process on record");
	CHECK(kill_count == 0, "ready_signal: no signal yet");
	CHECK(notify_closed == 1, "ready_signal: the pipe closed once");
}

/* The thermal emergency ends the wait for the readiness too. */
static void
case_ready_emergency(
	void)
{
	struct service *service;

	reset();
	service = add_service("slow", 1);
	service->notify_timeout = 300;
	plan_signal(1000U, SIGUSR2);
	RUN((void)spawn_service(service), "ready_emergency");
	CHECK(now_ms < 1200U, "ready_emergency: at once");
	CHECK(emergency_requested == 1, "ready_emergency: emergency");
	CHECK(service->pid == FIRST_PID, "ready_emergency: the process on record");
}

/* A request on the control socket is answered during the wait, and ends it. */
static void
case_ready_request(
	void)
{
	struct service *service;
	int answered;

	reset();
	service = add_service("slow", 1);
	service->notify_timeout = 300;
	plan_request(1000U, "ZSV1 POWEROFF\n");
	RUN((void)spawn_service(service), "ready_request");
	answered = answer_has(0, "ZSV1 OK scheduled\n");
	CHECK(answered, "ready_request: answered");
	CHECK(action_requested == INIT_ACTION_POWEROFF, "ready_request: power-off");
	CHECK(now_ms < 1200U, "ready_request: at once");
	CHECK(service->pid == FIRST_PID, "ready_request: the process on record");
	CHECK(kill_count == 0, "ready_request: no signal yet");
}

/* The other requests do not end the wait: one that reads is answered, one that starts is held. */
static void
case_ready_serves(
	void)
{
	struct service *service;
	int answered;
	int status;

	reset();
	service = add_service("slow", 1);
	plan_request(1000U, "ZSV1 LIST\n");
	plan_request(2000U, "ZSV1 START slow\n");
	record_at = 5000U;
	status = -2;
	RUN(status = spawn_service(service), "ready_serves");
	CHECK(status == 0, "ready_serves: started");
	CHECK(service->state == SERVICE_RUNNING, "ready_serves: running");
	CHECK(kill_count == 0, "ready_serves: no signal");
	answered = answer_has(0, "ZSV1 SERVICE slow starting 1 ");
	CHECK(answered, "ready_serves: the list");
	CHECK(deferred_count == 1, "ready_serves: the start held");
	CHECK(fork_count == 1, "ready_serves: one process");
}

/* A readiness record that is there already counts, whatever was asked meanwhile. */
static void
case_ready_beside_action(
	void)
{
	struct service *service;
	int status;

	reset();
	service = add_service("quick", 1);
	plan_signal(1000U, SIGTERM);
	record_at = 1000U;
	status = -2;
	RUN(status = spawn_service(service), "ready_beside_action");
	CHECK(status == 0, "ready_beside_action: started");
	CHECK(service->state == SERVICE_RUNNING, "ready_beside_action: running");
	CHECK(kill_count == 0, "ready_beside_action: no signal");
}

/* A service that ended without a record is collected, whatever was asked meanwhile. */
static void
case_ready_ended_beside_action(
	void)
{
	struct service *service;

	reset();
	service = add_service("broken", 1);
	plan_signal(1000U, SIGTERM);
	record_closed_at = 1000U;
	RUN((void)spawn_service(service), "ready_ended");
	CHECK(service->state == SERVICE_FAILED, "ready_ended: failed state");
	CHECK(service->pid == 0, "ready_ended: no process on record");
	CHECK(processes[0].collected, "ready_ended: collected");
}

/* The services after the one that was waited for are not started. */
static void
case_round_stops(
	void)
{
	struct service *first;
	struct service *second;

	reset();
	first = add_service("first", 1);
	second = add_service("second", 0);
	plan_signal(1000U, SIGINT);
	RUN(start_round(START_ROUND_ALL), "round_stops");
	CHECK(first->pid == FIRST_PID, "round_stops: the first on record");
	CHECK(second->pid == 0, "round_stops: the second not started");
	CHECK(fork_count == 1, "round_stops: one process");
	CHECK(now_ms < 1200U, "round_stops: at once");
}

/* The shutdown stops the service whose start was given up, and starts nothing. */
static void
case_abandoned_is_stopped(
	void)
{
	struct service *service;

	reset();
	service = add_service("slow", 1);
	service->restart_always = 1;
	service->notify_timeout = 300;
	plan_signal(1000U, SIGUSR1);
	RUN((void)spawn_service(service), "abandoned");

	/* The shutdown never returns; it ends in the mock of pause. */
	if (setjmp(paused_here) == 0)
		RUN(shutdown_system((enum init_action)action_requested), "abandoned");
	CHECK(kill_count == 1, "abandoned: one signal");
	CHECK(killed_pids[0] == FIRST_PID && killed_signals[0] == SIGTERM, "abandoned: SIGTERM to it");
	CHECK(service->pid == 0, "abandoned: stopped");
	CHECK(fork_count == 1, "abandoned: no second process");
	CHECK(poweroff_count == 1 && other_action_count == 0, "abandoned: one power-off");
}

/* Without a request, a service that ended is started again after its pause. */
static void
case_reap_restarts(
	void)
{
	struct service *service;

	reset();
	service = add_service("daemon", 0);
	service->restart_always = 1;
	(void)add_running(service);
	processes[0].ends_at = 0;
	RUN(reap_children(), "reap_restarts");
	CHECK(fork_count == 1, "reap_restarts: started again");
	CHECK(service->state == SERVICE_RUNNING, "reap_restarts: running");
	CHECK(service->pid == FIRST_PID + 1, "reap_restarts: a new process");
	CHECK(now_ms == 1000U, "reap_restarts: after a second");
}

/* Lets a service end a number of times, each time so long after its start; returns the starts that followed. */
static int
run_ends(
	struct service *service,
	int ends,
	uint64_t lives,
	int status)
{
	struct process *process;
	int before;
	int index;

	before = fork_count;

	/* Each end is found when it comes; a service that was left stopped has no more. */
	for (index = 0; index < ends; index++) {
		process = process_of(service->pid);
		if (process == NULL)
			break;
		process->status = status;
		process->ends_at = now_ms + lives;
		now_ms = process->ends_at;
		reap_children();
	}

	return fork_count - before;
}

/* A service that keeps ending soon is given up, but not the login of the console. */
static void
case_quick_ends(
	void)
{
	struct service *service;
	volatile uint64_t before;
	volatile int starts;

	/* A daemon that ends at once, whatever its status, is started again five times. */
	reset();
	service = add_service("daemon", 0);
	service->restart_always = 1;
	(void)spawn_service(service);
	starts = 0;
	RUN(starts = run_ends(service, 10, 100U, EXITED_ONE), "quick_ends");
	CHECK(starts == 5, "quick_ends: a daemon is given up after five");
	CHECK(service->pid == 0, "quick_ends: the daemon is left stopped");

	/* The ends of one that ran for a good while do not add up. */
	reset();
	service = add_service("daemon", 0);
	service->restart_failure = 1;
	(void)spawn_service(service);
	RUN(starts = run_ends(service, 10, 60000U, EXITED_ONE), "steady_ends");
	CHECK(starts == 10, "steady_ends: started again each time");
	RUN(starts = run_ends(service, 10, 59999U, EXITED_ONE), "steady_ends");
	CHECK(starts == 4, "steady_ends: the last long run counts as the first of five");

	/* The getty of the console comes back however often it ends. */
	reset();
	service = add_service("getty", 0);
	service->type = SERVICE_RESPAWN;
	service->restart_always = 1;
	(void)spawn_service(service);
	RUN(starts = run_ends(service, 5, 100U, EXITED_ONE), "respawn_ends");
	CHECK(starts == 5, "respawn_ends: the first five");
	CHECK(now_ms == 5500U, "respawn_ends: a second before each of them");
	before = now_ms;
	RUN(starts = run_ends(service, 15, 100U, EXITED_ONE), "respawn_ends");
	CHECK(starts == 15, "respawn_ends: never given up");
	CHECK(now_ms - before == 15U * 5100U, "respawn_ends: five seconds before each later one");
	RUN(starts = run_ends(service, 3, 2000U, 127 << 8), "respawn_ends");
	CHECK(starts == 3, "respawn_ends: a session that ended with 127");

	/* A request for the power ends the longer pause. */
	before = now_ms;
	plan_signal(now_ms + 1500U, SIGUSR1);
	RUN(starts = run_ends(service, 1, 0U, EXITED_ONE), "respawn_action");
	CHECK(starts == 0, "respawn_action: not started");
	CHECK(now_ms - before == 1500U, "respawn_action: at once");

	/* A getty that is not there is given up. */
	reset();
	service = add_service("getty", 0);
	service->type = SERVICE_RESPAWN;
	service->restart_always = 1;
	(void)spawn_service(service);
	RUN(starts = run_ends(service, 10, 10U, 127 << 8), "respawn_missing");
	CHECK(starts == 5, "respawn_missing: given up after five");
}

/* After a request, the services that end are collected and not started again. */
static void
case_reap_after_action(
	void)
{
	struct service *service;
	int index;

	reset();

	/* Eight services that all end, as they do when their disk is gone. */
	for (index = 0; index < 8; index++) {
		service = add_service("daemon", 0);
		service->restart_always = 1;
		(void)add_running(service);
		processes[index].ends_at = 0;
	}

	action_requested = INIT_ACTION_POWEROFF;
	RUN(reap_children(), "reap_after_action");
	CHECK(fork_count == 0, "reap_after_action: nothing started");
	CHECK(now_ms == 0, "reap_after_action: no pause");

	/* Every one was collected and written down. */
	for (index = 0; index < 8; index++) {
		CHECK(processes[index].collected, "reap_after_action: collected");
		CHECK(services[index].pid == 0, "reap_after_action: no process on record");
	}
}

/* A signal that comes in the pause before a restart cancels it and the ones behind it. */
static void
case_reap_signal_in_pause(
	void)
{
	struct service *service;
	int index;

	reset();

	/* Two services that end at once. */
	for (index = 0; index < 2; index++) {
		service = add_service("daemon", 0);
		service->restart_always = 1;
		(void)add_running(service);
		processes[index].ends_at = 0;
	}

	plan_signal(500U, SIGUSR1);
	RUN(reap_children(), "reap_signal");
	CHECK(fork_count == 0, "reap_signal: nothing started");
	CHECK(now_ms == 500U, "reap_signal: at once");
	CHECK(processes[1].collected, "reap_signal: the other collected");
}

/* A request that comes in the pause is answered before the restart, and cancels it. */
static void
case_reap_request_in_pause(
	void)
{
	struct service *service;
	int answered;
	int index;

	reset();

	/* Two services that end at once. */
	for (index = 0; index < 2; index++) {
		service = add_service("daemon", 0);
		service->restart_always = 1;
		(void)add_running(service);
		processes[index].ends_at = 0;
	}

	plan_request(500U, "ZSV1 REBOOT\n");
	RUN(reap_children(), "reap_request");
	answered = answer_has(0, "ZSV1 OK scheduled\n");
	CHECK(answered, "reap_request: answered");
	CHECK(action_requested == INIT_ACTION_REBOOT, "reap_request: reboot");
	CHECK(fork_count == 0, "reap_request: nothing started");
	CHECK(now_ms <= 1000U, "reap_request: within the pause");
}

/* The service that another stood in for starts when that one ends, but not after a request. */
static void
case_replaced(
	void)
{
	struct service *greeter;
	struct service *getty;

	/* Without a request the console's login comes. */
	reset();
	greeter = add_service("greeter", 0);
	getty = add_service("getty", 0);
	strcpy(greeter->replaces, "getty");
	getty->state = SERVICE_SKIPPED;
	(void)add_running(greeter);
	processes[0].ends_at = 0;
	RUN(reap_children(), "replaced");
	CHECK(fork_count == 1, "replaced: started");
	CHECK(getty->state == SERVICE_RUNNING, "replaced: running");

	/* After a request it does not. */
	reset();
	greeter = add_service("greeter", 0);
	getty = add_service("getty", 0);
	strcpy(greeter->replaces, "getty");
	getty->state = SERVICE_SKIPPED;
	(void)add_running(greeter);
	processes[0].ends_at = 0;
	action_requested = INIT_ACTION_HALT;
	RUN(reap_children(), "replaced_action");
	CHECK(fork_count == 0, "replaced_action: nothing started");
	CHECK(getty->state == SERVICE_SKIPPED, "replaced_action: still held back");
}

/* The console's login is left out of the boot's rounds and started by its own. */
static void
case_last_round(
	void)
{
	struct service *getty;
	struct service *late;

	reset();
	getty = add_service("getty", 0);
	getty->last = 1;
	late = add_service("late", 0);
	late->late = 1;
	login_first = 1;
	RUN(start_enabled_services(), "last_round");
	CHECK(late->state == SERVICE_RUNNING, "last_round: the late service runs");
	CHECK(getty->state == SERVICE_STOPPED, "last_round: the login waits");
	CHECK(fork_count == 1, "last_round: one process");
	last_round_begun = 1;
	RUN(start_round(START_ROUND_LAST), "last_round");
	CHECK(getty->state == SERVICE_RUNNING, "last_round: the login runs");
	CHECK(fork_count == 2, "last_round: started once");
}

/* A greeter that gives up while the boot starts services gives the login its round; one still up keeps it back. */
static void
case_last_replaced(
	void)
{
	struct service *greeter;
	struct service *getty;
	struct service *slow;

	/* The greeter ends while a service comes up. */
	reset();
	greeter = add_service("greeter", 0);
	strcpy(greeter->replaces, "getty");
	getty = add_service("getty", 0);
	getty->last = 1;
	slow = add_service("slow", 1);
	(void)add_running(greeter);
	processes[0].ends_at = 500U;
	RUN(start_enabled_services(), "last_replaced");
	CHECK(slow->pid == 0, "last_replaced: the slow one gave up");
	CHECK(greeter->pid == 0, "last_replaced: the greeter ended");
	CHECK(getty->state == SERVICE_STOPPED, "last_replaced: the login waits");
	last_round_begun = 1;
	RUN(start_round(START_ROUND_LAST), "last_replaced");
	CHECK(getty->state == SERVICE_RUNNING, "last_replaced: the login runs");

	/* The greeter stays up through the last round and ends after it. */
	reset();
	greeter = add_service("greeter", 0);
	strcpy(greeter->replaces, "getty");
	getty = add_service("getty", 0);
	getty->last = 1;
	RUN(start_enabled_services(), "last_kept");
	last_round_begun = 1;
	RUN(start_round(START_ROUND_LAST), "last_kept");
	CHECK(getty->state == SERVICE_SKIPPED, "last_kept: the login is stood in for");
	processes[0].ends_at = now_ms;
	RUN(reap_children(), "last_kept");
	CHECK(getty->state == SERVICE_RUNNING, "last_kept: the login follows the greeter");
}

/* A start held behind the request is refused, and its client is told. */
static void
case_start_refused(
	void)
{
	struct service *service;
	struct zsv1_request request;
	int answered;

	reset();
	service = add_service("later", 0);

	/* One start is held, as while a oneshot service ran. */
	connect_client("");
	memset(&request, 0, sizeof(request));
	request.command = ZSV1_COMMAND_START;
	strcpy(request.service, "later");
	deferred_requests[0].client = waiting_clients[0];
	deferred_requests[0].request = request;
	deferred_count = 1;
	waiting_count = 0;

	action_requested = INIT_ACTION_POWEROFF;
	RUN(handle_deferred_requests(), "start_refused");
	CHECK(fork_count == 0, "start_refused: nothing started");
	CHECK(service->state == SERVICE_STOPPED, "start_refused: stopped");
	answered = answer_has(0, " start-failed\n");
	CHECK(answered, "start_refused: the client is told");
}

/* A service that never was ready and ignores SIGTERM is killed after its grace period. */
static void
case_unready_ignores_term(
	void)
{
	struct service *service;
	int status;
	int error;

	reset();
	service = add_service("deaf", 1);
	next_term_takes = NEVER;
	status = -2;
	error = 0;
	RUN(status = spawn_service(service); error = errno, "unready_deaf");
	CHECK(status == -1, "unready_deaf: failed");
	CHECK(error == ETIMEDOUT, "unready_deaf: the reason");
	CHECK(kill_count == 2, "unready_deaf: two signals");
	CHECK(killed_signals[0] == SIGTERM && killed_signals[1] == SIGKILL, "unready_deaf: SIGTERM, then SIGKILL");
	CHECK(killed_pids[1] == FIRST_PID, "unready_deaf: SIGKILL to it");
	CHECK(now_ms >= 15000U && now_ms < 16000U, "unready_deaf: the grace period between them");
	CHECK(service->state == SERVICE_FAILED, "unready_deaf: failed state");
	CHECK(service->pid == 0, "unready_deaf: no process on record");
	CHECK(processes[0].collected, "unready_deaf: collected");
}

/* A service that takes its time to stop, but less than the grace period, is not killed. */
static void
case_unready_slow_to_stop(
	void)
{
	struct service *service;

	reset();
	service = add_service("tidy", 1);
	next_term_takes = 4000U;
	RUN((void)spawn_service(service), "unready_tidy");
	CHECK(kill_count == 1, "unready_tidy: SIGTERM alone");
	CHECK(processes[0].collected, "unready_tidy: collected");
	CHECK(service->state == SERVICE_FAILED, "unready_tidy: failed state");
	CHECK(service->pid == 0, "unready_tidy: no process on record");
}

/* A process stuck in the kernel is left behind, and the boot goes on. */
static void
case_unready_stuck(
	void)
{
	struct service *service;
	struct service *next;

	reset();
	service = add_service("stuck", 1);
	next = add_service("next", 0);
	next_term_takes = NEVER;
	next_kill_takes = NEVER;
	RUN(start_round(START_ROUND_ALL), "unready_stuck");
	CHECK(kill_count == 2, "unready_stuck: two signals");
	CHECK(now_ms >= 20000U && now_ms < 21000U, "unready_stuck: two grace periods");
	CHECK(service->state == SERVICE_FAILED, "unready_stuck: failed state");
	CHECK(service->pid == 0, "unready_stuck: left behind");
	CHECK(next->state == SERVICE_RUNNING, "unready_stuck: the next one started");
}

/* A request that comes while the service is being ended leaves it to the shutdown. */
static void
case_unready_then_action(
	void)
{
	struct service *service;
	int status;
	int error;

	reset();
	service = add_service("deaf", 1);
	next_term_takes = NEVER;
	plan_signal(11000U, SIGUSR1);
	status = -2;
	error = 0;
	RUN(status = spawn_service(service); error = errno, "unready_action");
	CHECK(status == -1, "unready_action: not started");
	CHECK(error == ECANCELED, "unready_action: the reason");
	CHECK(now_ms < 11200U, "unready_action: at once");
	CHECK(kill_count == 1, "unready_action: SIGTERM alone so far");
	CHECK(service->pid == FIRST_PID, "unready_action: the process on record");
}

/* A request on the control socket is answered while the service is being ended. */
static void
case_unready_then_request(
	void)
{
	struct service *service;
	int answered;

	reset();
	service = add_service("deaf", 1);
	next_term_takes = NEVER;
	plan_request(11000U, "ZSV1 POWEROFF\n");
	RUN((void)spawn_service(service), "unready_request");
	answered = answer_has(0, "ZSV1 OK scheduled\n");
	CHECK(answered, "unready_request: answered");
	CHECK(now_ms < 11200U, "unready_request: at once");
	CHECK(service->pid == FIRST_PID, "unready_request: the process on record");
}

/* Another service that ends meanwhile is not swallowed: it is started again afterwards. */
static void
case_unready_beside_other(
	void)
{
	struct service *other;
	struct service *service;

	reset();
	other = add_service("other", 0);
	other->restart_always = 1;
	(void)add_running(other);
	processes[0].ends_at = 11000U;
	service = add_service("deaf", 1);
	next_term_takes = NEVER;
	RUN((void)spawn_service(service), "unready_other");
	CHECK(service->pid == 0, "unready_other: ended");
	CHECK(any_child_waits == 0, "unready_other: no other child collected");
	CHECK(other->pid == FIRST_PID, "unready_other: the other still on record");
	RUN(reap_children(), "unready_other");
	CHECK(other->pid == FIRST_PID + 2, "unready_other: started again");
}

/* A oneshot is still waited for without a limit. */
static void
case_oneshot_has_no_limit(
	void)
{
	struct service *service;
	int status;

	reset();
	service = add_service("long", 0);
	service->type = SERVICE_ONESHOT;
	next_term_takes = NEVER;
	next_ends_after = 600000U;
	status = -2;
	RUN(status = spawn_service(service), "oneshot_long");
	CHECK(status == 0, "oneshot_long: done");
	CHECK(service->state == SERVICE_COMPLETED, "oneshot_long: completed");
	CHECK(kill_count == 0, "oneshot_long: no signal");
}

/* A process that was left behind is collected later without touching the one started after it. */
static void
case_unready_left_behind(
	void)
{
	struct service *service;

	reset();
	service = add_service("stuck", 1);
	service->restart_always = 1;
	next_term_takes = NEVER;
	next_kill_takes = NEVER;
	RUN((void)spawn_service(service), "left_behind");
	record_at = now_ms;
	RUN((void)spawn_service(service), "left_behind");
	CHECK(service->pid == FIRST_PID + 1, "left_behind: started again");
	processes[0].ends_at = now_ms;
	RUN(reap_children(), "left_behind");
	CHECK(processes[0].collected, "left_behind: the old one collected");
	CHECK(service->pid == FIRST_PID + 1, "left_behind: the new one's process kept");
	CHECK(service->state == SERVICE_RUNNING, "left_behind: the new one running");
	CHECK(fork_count == 2, "left_behind: no third process");
}

/* STOP and RESTART of the service being started are held, and the ninth request is refused. */
static void
case_ready_holds(
	void)
{
	struct service *service;
	int answered;
	int index;

	reset();
	service = add_service("slow", 1);
	plan_request(1000U, "ZSV1 STOP slow\n");
	plan_request(1000U, "ZSV1 RESTART slow\n");
	for (index = 0; index < 7; index++)
		plan_request(2000U, "ZSV1 START slow\n");
	record_at = 5000U;
	RUN((void)spawn_service(service), "holds");
	CHECK(kill_count == 0, "holds: no signal");
	CHECK(fork_count == 1, "holds: one process");
	CHECK(deferred_count == 8, "holds: eight held");
	answered = answer_has(8, "service-starting");
	CHECK(answered, "holds: the ninth refused");
}

/* Once a power-off was asked for, the connections behind it are not taken. */
static void
case_ready_stops_accepting(
	void)
{
	struct service *service;
	int answered;

	reset();
	service = add_service("slow", 1);
	service->notify_timeout = 300;
	plan_request(1000U, "ZSV1 POWEROFF\n");
	plan_request(1000U, "ZSV1 LIST\n");
	RUN((void)spawn_service(service), "stops_accepting");
	answered = answer_has(0, "ZSV1 OK scheduled\n");
	CHECK(answered, "stops_accepting: the power-off answered");
	CHECK(waiting_count == 1, "stops_accepting: the next connection left");
}

/* A wait that fails, the service's process being gone, still ends the start as failed. */
static void
case_unready_already_gone(
	void)
{
	struct service *service;
	int status;
	int error;

	reset();
	service = add_service("gone", 1);
	next_is_gone = 1;
	status = -2;
	error = 0;
	RUN(status = spawn_service(service); error = errno, "already_gone");
	CHECK(status == -1, "already_gone: failed");
	CHECK(error == ETIMEDOUT, "already_gone: the reason of the start's failure");
	CHECK(service->state == SERVICE_FAILED, "already_gone: failed state");
	CHECK(service->pid == 0, "already_gone: no process on record");
	CHECK(kill_count == 1, "already_gone: SIGTERM alone");
	CHECK(now_ms < 11000U, "already_gone: no grace period waited");
}

/* Adds a running service that takes a second to stop, to stop while others end. */
static struct service *
add_slow_to_stop(
	void)
{
	struct service *service;
	struct process *process;

	service = add_service("slow_stop", 0);
	(void)add_running(service);
	process = process_of(service->pid);
	process->term_takes = 1000U;
	return service;
}

/* Adds a running greeter and the getty it stands in for, which is held back. */
static struct service *
add_greeter_and_getty(
	struct service **getty)
{
	struct service *greeter;

	greeter = add_service("greeter", 0);
	*getty = add_service("getty", 0);
	strcpy(greeter->replaces, "getty");
	(*getty)->state = SERVICE_SKIPPED;
	(void)add_running(greeter);
	return greeter;
}

/* A greeter that ends while another service is stopped gives the console its login. */
static void
case_stop_beside_greeter(
	void)
{
	struct service *slow;
	struct service *greeter;
	struct service *getty;

	reset();
	slow = add_slow_to_stop();
	greeter = add_greeter_and_getty(&getty);
	processes[1].ends_at = 500U;
	RUN((void)stop_service(slow), "stop_greeter");
	CHECK(now_ms >= 1000U, "stop_greeter: the stop waited");
	CHECK(greeter->pid == 0, "stop_greeter: the greeter collected meanwhile");
	CHECK(fork_count == 0, "stop_greeter: nothing started inside the wait");
	RUN(reap_children(), "stop_greeter");
	CHECK(fork_count == 1, "stop_greeter: one start");
	CHECK(getty->state == SERVICE_RUNNING, "stop_greeter: the getty runs");
	CHECK(slow->state == SERVICE_STOPPED, "stop_greeter: the stopped one stays stopped");
}

/* A service to be restarted that ends while another is stopped is started again after its pause. */
static void
case_stop_beside_restart(
	void)
{
	struct service *slow;
	struct service *other;
	uint64_t before;

	reset();
	slow = add_slow_to_stop();
	other = add_service("other", 0);
	other->restart_always = 1;
	(void)add_running(other);
	processes[1].ends_at = 500U;
	RUN((void)stop_service(slow), "stop_restart");
	CHECK(fork_count == 0, "stop_restart: nothing started inside the wait");
	before = now_ms;
	RUN(reap_children(), "stop_restart");
	CHECK(fork_count == 1, "stop_restart: started again");
	CHECK(other->state == SERVICE_RUNNING, "stop_restart: running");
	CHECK(other->pid == FIRST_PID + 2, "stop_restart: a new process");
	CHECK(other->failures == 1, "stop_restart: counted as a restart");
	CHECK(now_ms - before == 1000U, "stop_restart: after a second");
}

/* One that ended meanwhile and is stopped next stays down, and so does what it stood in for. */
static void
case_stop_beside_then_stop(
	void)
{
	struct service *slow;
	struct service *other;
	struct service *greeter;
	struct service *getty;

	reset();
	slow = add_slow_to_stop();
	other = add_service("other", 0);
	other->restart_always = 1;
	(void)add_running(other);
	greeter = add_greeter_and_getty(&getty);
	processes[1].ends_at = 500U;
	processes[2].ends_at = 500U;
	RUN((void)stop_service(slow), "stop_stop");
	RUN((void)stop_service(other), "stop_stop");
	RUN((void)stop_service(greeter), "stop_stop");
	RUN(reap_children(), "stop_stop");
	CHECK(fork_count == 0, "stop_stop: nothing started");
	CHECK(other->state == SERVICE_STOPPED, "stop_stop: stopped");
	CHECK(greeter->state == SERVICE_STOPPED, "stop_stop: the greeter stopped");
	CHECK(getty->state == SERVICE_SKIPPED, "stop_stop: the getty still held back");
}

/* An end during a restart of another service is decided after it too. */
static void
case_restart_beside_end(
	void)
{
	struct service *slow;
	struct service *other;
	struct zsv1_request request;
	int client;
	int answered;

	reset();
	slow = add_slow_to_stop();
	other = add_service("other", 0);
	other->restart_always = 1;
	(void)add_running(other);
	processes[1].ends_at = 500U;
	connect_client("");
	client = waiting_clients[0];
	waiting_count = 0;
	memset(&request, 0, sizeof(request));
	request.command = ZSV1_COMMAND_RESTART;
	strcpy(request.service, "slow_stop");
	RUN(dispatch_request(client, &request), "restart_beside");
	answered = answer_has(0, "ZSV1 OK restarted\n");
	CHECK(answered, "restart_beside: restarted");
	CHECK(fork_count == 1, "restart_beside: the restarted one alone so far");
	RUN(reap_children(), "restart_beside");
	CHECK(fork_count == 2, "restart_beside: the other started again");
	CHECK(other->state == SERVICE_RUNNING, "restart_beside: the other running");
	CHECK(slow->state == SERVICE_RUNNING, "restart_beside: the restarted one running");
}

/* After a power-off asked for during the stop, what ended meanwhile is not started. */
static void
case_stop_beside_action(
	void)
{
	struct service *slow;
	struct service *other;
	struct service *getty;

	reset();
	slow = add_slow_to_stop();
	other = add_service("other", 0);
	other->restart_always = 1;
	(void)add_running(other);
	(void)add_greeter_and_getty(&getty);
	processes[1].ends_at = 500U;
	processes[2].ends_at = 500U;
	plan_signal(700U, SIGUSR1);
	RUN((void)stop_service(slow), "stop_action");
	RUN(reap_children(), "stop_action");
	CHECK(action_requested == INIT_ACTION_POWEROFF, "stop_action: power-off");
	CHECK(fork_count == 0, "stop_action: nothing started");
	CHECK(getty->state == SERVICE_SKIPPED, "stop_action: the getty still held back");
}

/* A start that was asked for settles the earlier end: when it fails, nothing starts it again. */
static void
case_stop_beside_start_fails(
	void)
{
	struct service *slow;
	struct service *other;

	reset();
	slow = add_slow_to_stop();
	other = add_service("other", 1);
	other->restart_always = 1;
	(void)add_running(other);
	processes[1].ends_at = 500U;
	RUN((void)stop_service(slow), "stop_start");
	record_closed_at = now_ms;
	RUN((void)spawn_service(other), "stop_start");
	CHECK(other->state == SERVICE_FAILED, "stop_start: the start failed");
	RUN(reap_children(), "stop_start");
	CHECK(fork_count == 1, "stop_start: not started a second time");
}

/* An end left to be decided for a service that has a process again does nothing. */
static void
case_end_mark_on_running(
	void)
{
	struct service *greeter;
	struct service *getty;

	reset();
	greeter = add_greeter_and_getty(&getty);
	greeter->end_undecided = 1;
	RUN(reap_children(), "mark_running");
	CHECK(fork_count == 0, "mark_running: nothing started");
	CHECK(getty->state == SERVICE_SKIPPED, "mark_running: the getty still held back");
}

/* A start of a service that ran already when the request came is refused as busy. */
static void
case_held_start_of_running(
	void)
{
	struct service *up;
	struct service *slow;
	char expected[64];
	int answered;

	reset();
	up = add_service("up", 0);
	slow = add_service("slow", 1);
	RUN((void)spawn_service(up), "held_running");
	plan_request(1000U, "ZSV1 START up\n");
	record_at = 5000U;
	RUN((void)spawn_service(slow), "held_running");
	RUN(handle_deferred_requests(), "held_running");
	(void)snprintf(expected, sizeof(expected), "ZSV1 ERROR %d start-failed\n", EBUSY);
	answered = answer_has(0, expected);
	CHECK(answered, "held_running: busy");
	CHECK(fork_count == 2, "held_running: no other process");
}

/* A held start of a service that came up meanwhile is answered as started. */
static void
case_held_start_done(
	void)
{
	struct service *slow;
	struct service *later;
	int answered;

	reset();
	slow = add_service("slow", 1);
	later = add_service("later", 0);
	plan_request(1000U, "ZSV1 START slow\n");
	plan_request(1000U, "ZSV1 START later\n");
	record_at = 5000U;
	RUN((void)spawn_service(slow), "held_done");

	/* The boot goes on and starts the second one before the requests are carried out. */
	RUN((void)spawn_service(later), "held_done");
	RUN(handle_deferred_requests(), "held_done");
	answered = answer_has(0, "ZSV1 OK started\n");
	CHECK(answered, "held_done: the one that was starting");
	answered = answer_has(1, "ZSV1 OK started\n");
	CHECK(answered, "held_done: the one started after");
	CHECK(fork_count == 2, "held_done: no other process");
}

/* A service that came up and has ended again is started by the held request. */
static void
case_held_start_ended(
	void)
{
	struct service *slow;
	struct service *later;
	int answered;

	reset();
	slow = add_service("slow", 1);
	later = add_service("later", 0);
	plan_request(1000U, "ZSV1 START later\n");
	record_at = 5000U;
	RUN((void)spawn_service(slow), "held_ended");
	RUN((void)spawn_service(later), "held_ended");
	processes[1].ends_at = now_ms;
	RUN(reap_children(), "held_ended");
	RUN(handle_deferred_requests(), "held_ended");
	answered = answer_has(0, "ZSV1 OK started\n");
	CHECK(answered, "held_ended: started");
	CHECK(fork_count == 3, "held_ended: a new process");
	CHECK(later->state == SERVICE_RUNNING, "held_ended: running");
	CHECK(later->pid == FIRST_PID + 2, "held_ended: the new one on record");
}

/* After a power-off was asked for, a held start is refused even if the service came up. */
static void
case_held_start_after_action(
	void)
{
	struct service *slow;
	struct service *later;
	char expected[64];
	int answered;

	reset();
	slow = add_service("slow", 1);
	later = add_service("later", 0);
	plan_request(1000U, "ZSV1 START later\n");
	record_at = 5000U;
	RUN((void)spawn_service(slow), "held_action");
	RUN((void)spawn_service(later), "held_action");
	action_requested = INIT_ACTION_POWEROFF;
	RUN(handle_deferred_requests(), "held_action");
	(void)snprintf(expected, sizeof(expected), "ZSV1 ERROR %d start-failed\n", ECANCELED);
	answered = answer_has(0, expected);
	CHECK(answered, "held_action: refused");
	CHECK(fork_count == 2, "held_action: no other process");
}

/* A held stop of a service that came up meanwhile still stops it. */
static void
case_held_stop_after_up(
	void)
{
	struct service *slow;
	int answered;

	reset();
	slow = add_service("slow", 1);
	plan_request(1000U, "ZSV1 STOP slow\n");
	record_at = 5000U;
	RUN((void)spawn_service(slow), "held_stop");
	RUN(handle_deferred_requests(), "held_stop");
	answered = answer_has(0, "ZSV1 OK stopped\n");
	CHECK(answered, "held_stop: stopped");
	CHECK(slow->state == SERVICE_STOPPED, "held_stop: stopped state");
	CHECK(kill_count == 1, "held_stop: one signal");
}

/* A greeter that ends inside a stop asked for during the desktop's wait gives the login at once. */
static void
case_desktop_wait_stop(
	void)
{
	struct service *slow;
	struct service *greeter;
	struct service *getty;
	struct service *network;
	struct process *process;
	int answered;

	reset();
	slow = add_slow_to_stop();
	greeter = add_service("greeter", 0);
	greeter->desktop = 1;
	strcpy(greeter->replaces, "getty");
	(void)add_running(greeter);
	getty = add_service("getty", 0);
	network = add_service("net", 1);
	network->late = 1;
	network->notify_timeout = 30;
	login_first = 1;
	plan_request(100U, "ZSV1 STOP slow_stop\n");
	processes[1].ends_at = 600U;
	RUN(start_enabled_services(), "desktop_stop");
	answered = answer_has(0, "ZSV1 OK stopped\n");
	CHECK(answered, "desktop_stop: stopped");
	CHECK(slow->state == SERVICE_STOPPED, "desktop_stop: stopped state");
	CHECK(greeter->pid == 0, "desktop_stop: the greeter ended");
	CHECK(getty->state == SERVICE_RUNNING, "desktop_stop: the getty runs");
	process = process_of(getty->pid);
	CHECK(process != NULL, "desktop_stop: the getty's process");
	if (process != NULL)
		CHECK(process->started_at < 2000U, "desktop_stop: before the late service's readiness");
	CHECK(network->state == SERVICE_FAILED, "desktop_stop: the late service was tried");
}

/* One restarted on failure alone is started again when it failed during the stop. */
static void
case_stop_beside_failure(
	void)
{
	struct service *slow;
	struct service *other;

	reset();
	slow = add_slow_to_stop();
	other = add_service("other", 0);
	other->restart_failure = 1;
	(void)add_running(other);
	processes[1].ends_at = 500U;
	processes[1].status = EXITED_ONE;
	RUN((void)stop_service(slow), "stop_failure");
	RUN(reap_children(), "stop_failure");
	CHECK(fork_count == 1, "stop_failure: started again");
	CHECK(other->state == SERVICE_RUNNING, "stop_failure: running");
}

/* One restarted on failure alone stays down when it ended well during the stop. */
static void
case_stop_beside_success(
	void)
{
	struct service *slow;
	struct service *other;

	reset();
	slow = add_slow_to_stop();
	other = add_service("other", 0);
	other->restart_failure = 1;
	(void)add_running(other);
	processes[1].ends_at = 500U;
	RUN((void)stop_service(slow), "stop_success");
	RUN(reap_children(), "stop_success");
	CHECK(fork_count == 0, "stop_success: nothing started");
	CHECK(other->state == SERVICE_STOPPED, "stop_success: stopped");
}

/* The end of a disabled one is decided once: enabling it later starts nothing. */
static void
case_stop_beside_disabled(
	void)
{
	struct service *slow;
	struct service *other;

	reset();
	slow = add_slow_to_stop();
	other = add_service("other", 0);
	other->restart_always = 1;
	(void)add_running(other);
	processes[1].ends_at = 500U;
	RUN((void)stop_service(slow), "stop_disabled");
	other->enabled = 0;
	RUN(reap_children(), "stop_disabled");
	CHECK(fork_count == 0, "stop_disabled: nothing started while disabled");
	other->enabled = 1;
	RUN(reap_children(), "stop_disabled");
	CHECK(fork_count == 0, "stop_disabled: nothing started once enabled again");
	CHECK(other->state == SERVICE_STOPPED, "stop_disabled: stopped");
}

/*
 * A boot that waits for the desktop while a request stops a service: the
 * greeter runs, the getty it stands in for is not started yet, a late network
 * service will take its whole readiness time, and the display is shown while
 * the stop is under way.
 */
static struct service *
add_desktop_wait_stop(
	struct service **getty)
{
	struct service *greeter;
	struct service *network;

	(void)add_slow_to_stop();
	greeter = add_service("greeter", 0);
	greeter->desktop = 1;
	strcpy(greeter->replaces, "getty");
	(void)add_running(greeter);
	*getty = add_service("getty", 0);
	network = add_service("net", 1);
	network->late = 1;
	network->notify_timeout = 30;
	login_first = 1;
	plan_request(100U, "ZSV1 STOP slow_stop\n");
	shown_at = 500U;
	return greeter;
}

/* A greeter that ends after the display was shown, inside the stop, gives the login before the late services. */
static void
case_desktop_shown_greeter(
	void)
{
	struct service *greeter;
	struct service *getty;
	struct process *process;

	reset();
	greeter = add_desktop_wait_stop(&getty);
	processes[1].ends_at = 600U;
	RUN(start_enabled_services(), "shown_greeter");
	CHECK(greeter->pid == 0, "shown_greeter: the greeter ended");
	CHECK(getty->state == SERVICE_RUNNING, "shown_greeter: the getty runs");
	process = process_of(getty->pid);
	CHECK(process != NULL, "shown_greeter: the getty's process");
	if (process != NULL)
		CHECK(process->started_at < 3000U, "shown_greeter: before the late service's readiness");
}

/* A greeter that ends while a late service comes up gives the login before the next late service. */
static void
case_round_collects(
	void)
{
	struct service *greeter;
	struct service *getty;
	struct service *slow;
	struct service *silent;
	struct process *process;

	reset();
	greeter = add_service("greeter", 0);
	greeter->desktop = 1;
	strcpy(greeter->replaces, "getty");
	(void)add_running(greeter);
	getty = add_service("getty", 0);
	slow = add_service("slow", 1);
	slow->notify_timeout = 10;
	silent = add_service("silent", 1);
	silent->notify_timeout = 30;
	processes[0].ends_at = 500U;
	RUN(start_round(START_ROUND_ALL), "round_collects");
	CHECK(greeter->pid == 0, "round_collects: the greeter ended");
	CHECK(getty->state == SERVICE_RUNNING, "round_collects: the getty runs");
	process = process_of(getty->pid);
	CHECK(process != NULL, "round_collects: the getty's process");
	if (process != NULL)
		CHECK(process->started_at < 20000U, "round_collects: before the next late service");
}

/* A service that fails inside the stop is restarted before the late services, also once shown. */
static void
case_desktop_shown_restart(
	void)
{
	struct service *getty;
	struct service *other;
	struct process *process;

	reset();
	(void)add_desktop_wait_stop(&getty);
	other = add_service("other", 0);
	other->restart_failure = 1;
	(void)add_running(other);
	processes[2].ends_at = 600U;
	processes[2].status = EXITED_ONE;
	RUN(start_enabled_services(), "shown_restart");
	CHECK(other->state == SERVICE_RUNNING, "shown_restart: started again");
	process = process_of(other->pid);
	CHECK(process != NULL, "shown_restart: its new process");
	if (process != NULL)
		CHECK(process->started_at < 3000U, "shown_restart: before the late service's readiness");
}

/* A late service that requires the one restarted that way is started, not skipped. */
static void
case_desktop_shown_requires(
	void)
{
	struct service *getty;
	struct service *other;
	struct service *client;

	reset();
	(void)add_desktop_wait_stop(&getty);
	other = add_service("other", 0);
	other->restart_failure = 1;
	(void)add_running(other);
	processes[2].ends_at = 600U;
	processes[2].status = EXITED_ONE;
	client = add_service("client", 0);
	client->late = 1;
	strcpy(client->requires, "other");
	RUN(start_enabled_services(), "shown_requires");
	CHECK(other->state == SERVICE_RUNNING, "shown_requires: the required one runs");
	CHECK(client->state == SERVICE_RUNNING, "shown_requires: the late one started");
}

/*
 * Runs every case and reports the verdict.
 */
int
main(
	void)
{
	uid_t user;

	/* The test is never run with the right to signal the host's processes. */
	user = geteuid();
	if (user == 0) {
		printf("FAIL: not to be run as root\n");
		return 1;
	}

	/* Runs the cases; each starts from init's first state. */
	case_slow_ready();
	case_ready_timeout();
	case_ready_signal();
	case_ready_emergency();
	case_ready_request();
	case_ready_serves();
	case_ready_beside_action();
	case_ready_ended_beside_action();
	case_round_stops();
	case_round_collects();
	case_abandoned_is_stopped();
	case_reap_restarts();
	case_quick_ends();
	case_reap_after_action();
	case_reap_signal_in_pause();
	case_reap_request_in_pause();
	case_replaced();
	case_start_refused();
	case_unready_ignores_term();
	case_unready_slow_to_stop();
	case_unready_stuck();
	case_unready_then_action();
	case_unready_then_request();
	case_unready_beside_other();
	case_oneshot_has_no_limit();
	case_unready_left_behind();
	case_ready_holds();
	case_ready_stops_accepting();
	case_unready_already_gone();
	case_stop_beside_greeter();
	case_stop_beside_restart();
	case_stop_beside_then_stop();
	case_restart_beside_end();
	case_stop_beside_action();
	case_stop_beside_start_fails();
	case_end_mark_on_running();
	case_held_start_of_running();
	case_held_start_done();
	case_held_start_ended();
	case_held_start_after_action();
	case_held_stop_after_up();
	case_desktop_wait_stop();
	case_stop_beside_failure();
	case_stop_beside_success();
	case_stop_beside_disabled();
	case_desktop_shown_greeter();
	case_desktop_shown_restart();
	case_desktop_shown_requires();
	case_last_round();
	case_last_replaced();
	case_rcconf_broken();
	case_rcconf_defaults_broken();
	case_console_log();
	case_service_output();
	case_ready_notice();
	reset();

	/* Reports the failed checks. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/* Reads the two files the case chose, as init reads the system's two. */
static int
test_load_system(
	struct rcconf_model *model)
{
	return rcconf_load_merged(test_defaults_path, test_rcconf_path, model);
}

/* An rc.conf with one line indented wrongly: the boot goes on with the console's login, and a reload is refused. */
static void
case_rcconf_broken(
	void)
{
	struct rcconf_model *snapshot;
	struct service *getty;
	int enabled;
	int status;

	reset();

	/* A readable configuration is taken as it is. */
	snapshot = load_boot_snapshot();
	CHECK(snapshot != NULL && rcconf_service_enabled(snapshot, "networking", &enabled) == 0 && enabled == 1, "rcconf: a good file is used");
	free(snapshot);

	/* The broken one leaves the defaults and the console's login. */
	test_rcconf_path = "tests/init-start-rcconf-broken.conf";
	snapshot = load_boot_snapshot();
	CHECK(snapshot != NULL, "rcconf: the boot has a policy");
	if (snapshot != NULL) {
		CHECK(rcconf_service_enabled(snapshot, "getty_console", &enabled) == 0 && enabled == 1, "rcconf: the console login is enabled");
		CHECK(rcconf_service_enabled(snapshot, "accountd", &enabled) == 0 && enabled == 1, "rcconf: the defaults are kept");
		CHECK(rcconf_service_enabled(snapshot, "networking", &enabled) != 0, "rcconf: nothing of the broken file is used");
	}
	free(snapshot);

	/* A reload of it changes nothing. */
	getty = add_service("networking", 0);
	getty->enabled = 1;
	status = reload_policy();
	CHECK(status != 0, "rcconf: the reload is refused");
	CHECK(getty->enabled == 1, "rcconf: the reload changes nothing");
	test_rcconf_path = "userland/base/etc/rc.conf";
}

/* With the defaults broken too, the console's login is all that is enabled. */
static void
case_rcconf_defaults_broken(
	void)
{
	struct rcconf_model *snapshot;
	int enabled;

	reset();
	test_rcconf_path = "tests/init-start-rcconf-broken.conf";
	test_defaults_path = "tests/init-start-defaults-broken.conf";

	snapshot = load_boot_snapshot();
	CHECK(snapshot != NULL, "rcconf defaults: the boot has a policy");
	if (snapshot != NULL) {
		CHECK(snapshot->service_count == 1, "rcconf defaults: one service");
		CHECK(rcconf_service_enabled(snapshot, "getty_console", &enabled) == 0 && enabled == 1, "rcconf defaults: the console login");
	}
	free(snapshot);
	test_rcconf_path = "userland/base/etc/rc.conf";
	test_defaults_path = "userland/base/etc/defaults/rc.conf";
}

/* Asks for the console log's hold and takes what it wrote on the standard error. */
static void
run_console_log(
	char *text,
	size_t size)
{
	int ends[2];
	int saved;
	int made;
	ssize_t got;

	made = pipe(ends);
	CHECK(made == 0, "console log: a pipe for the standard error");
	saved = dup(2);
	(void)dup2(ends[1], 2);
	(void)close(ends[1]);

	keep_kernel_log_off_console();

	(void)dup2(saved, 2);
	(void)close(saved);
	got = read(ends[0], text, size - 1U);
	if (got < 0)
		got = 0;
	text[got] = '\0';
	(void)close(ends[0]);
}

/* The kernel is asked once; a kernel without the request and a system without the device are silent. */
static void
case_console_log(
	void)
{
	static const char refused[] = "init: kernel messages stay on the console: ";
	char text[256];
	const char *line_end;

	/* The kernel takes it: one request for OFF, the device closed, nothing said. */
	reset();
	run_console_log(text, sizeof(text));
	CHECK(console_log_count == 1, "console log: asked once");
	CHECK(console_log_value == KERN_SYSTEM_CONSOLE_LOG_OFF, "console log: asked for off");
	CHECK(system_closed == 1, "console log: the device is closed");
	CHECK(text[0] == '\0', "console log: nothing said");

	/* A kernel that does not know the request: silent. */
	reset();
	console_log_errno = ENOTTY;
	run_console_log(text, sizeof(text));
	CHECK(console_log_count == 1, "console log old kernel: asked");
	CHECK(system_closed == 1, "console log old kernel: closed");
	CHECK(text[0] == '\0', "console log old kernel: nothing said");

	/* A refusal is said in one line. */
	reset();
	console_log_errno = EPERM;
	run_console_log(text, sizeof(text));
	CHECK(strncmp(text, refused, sizeof(refused) - 1U) == 0, "console log refused: says so");
	line_end = strchr(text, '\n');
	CHECK(line_end != NULL && line_end[1] == '\0', "console log refused: one line");
	CHECK(system_closed == 1, "console log refused: closed");

	/* Without the device there is nothing to ask, and nothing said. */
	reset();
	system_open_errno = ENOENT;
	run_console_log(text, sizeof(text));
	CHECK(console_log_count == 0, "console log no device: not asked");
	CHECK(system_closed == 0, "console log no device: nothing closed");
	CHECK(text[0] == '\0', "console log no device: nothing said");

	/* A device that cannot be opened for another reason is said, and the boot goes on. */
	reset();
	system_open_errno = EACCES;
	run_console_log(text, sizeof(text));
	CHECK(console_log_count == 0, "console log no open: not asked");
	CHECK(strncmp(text, refused, sizeof(refused) - 1U) == 0, "console log no open: says so");
}

/* Starts a service as its own child does, up to the program; returns whether the program was run. */
static int
run_service_program(
	struct service *service)
{
	next_fork_is_child = 1;
	if (setjmp(program_runs) == 0) {
		(void)spawn_service(service);
		return 0;
	}

	/* Succeeded: the child came to its program. */
	return 1;
}

/* A service's standard output is /dev/null, its standard input and error init's own. */
static void
case_service_output(
	void)
{
	static const enum service_type types[] = {
		SERVICE_DAEMON, SERVICE_ONESHOT, SERVICE_RESPAWN
	};
	struct service *service;
	size_t index;
	int ran;

	/* Every kind of service. */
	for (index = 0; index < sizeof(types) / sizeof(types[0]); index++) {
		reset();
		service = add_service("thermal", 0);
		service->type = types[index];
		ran = run_service_program(service);
		CHECK(ran, "service output: the program is run");
		CHECK(child_streams[1] == NULL_DESCRIPTOR, "service output: the standard output is the null device");
		CHECK(child_streams[0] == -1, "service output: the standard input stays");
		CHECK(child_streams[2] == -1, "service output: the standard error stays");
		CHECK(null_closed == 1, "service output: the spare descriptor is closed");
	}

	/* Without the null device the service runs with the console. */
	reset();
	null_open_errno = ENOENT;
	service = add_service("thermal", 0);
	ran = run_service_program(service);
	CHECK(ran, "service output no device: the program is run");
	CHECK(child_streams[1] == -1, "service output no device: the standard output stays");
	CHECK(null_closed == 0, "service output no device: nothing closed");
}

/* Starts a service that is ready at a moment, and takes what init wrote on the standard error meanwhile. */
static void
run_ready_notice(
	const char *name,
	uint64_t ready_at,
	char *text,
	size_t size)
{
	struct service *service;
	int ends[2];
	int saved;
	int made;
	int status;
	ssize_t got;

	/* The service, and a pipe in the place of the standard error. */
	reset();
	service = add_service(name, 1);
	service->notify_timeout = 300;
	record_at = ready_at;
	made = pipe(ends);
	CHECK(made == 0, "ready notice: a pipe for the standard error");
	saved = dup(2);
	(void)dup2(ends[1], 2);
	(void)close(ends[1]);

	status = -2;
	RUN(status = spawn_service(service), "ready_notice");

	/* The standard error is back before anything is checked. */
	(void)dup2(saved, 2);
	(void)close(saved);
	CHECK(status == 0, "ready notice: started");
	got = read(ends[0], text, size - 1U);
	if (got < 0)
		got = 0;
	text[got] = '\0';
	(void)close(ends[0]);
}

/* A wait longer than a moment is said once, with the service's name; a usual one is silent. */
static void
case_ready_notice(
	void)
{
	static const char notice[] = "init: waiting for slow to be ready\n";
	char text[512];
	const char *found;
	const char *again;

	/* Ready after two seconds: nothing is said of the wait. */
	run_ready_notice("slow", 2000U, text, sizeof(text));
	found = strstr(text, "waiting for");
	CHECK(found == NULL, "ready notice: a short wait is silent");

	/* Ready after thirty: one line, no more. */
	run_ready_notice("slow", 30000U, text, sizeof(text));
	found = strstr(text, notice);
	CHECK(found != NULL, "ready notice: a long wait is said");
	again = NULL;
	if (found != NULL)
		again = strstr(found + sizeof(notice) - 1U, "waiting for");
	CHECK(again == NULL, "ready notice: said once");
}
