/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the signals init takes, of its power-off when the disk of the
 * programs is gone, of what it does while the action fails, and of its answer
 * to the power button: userland/base/init/main.c, unchanged.
 *
 * Every call of main.c that would act on the host is replaced by a mock, and
 * init's own main is never run.  The script that builds this test refuses to
 * run an object that still refers to one of those calls.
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

/* The most calls of one kind a case records. */
#define RECORD_MAX 8

/* The descriptor the mock of open gives for the system's device; no real descriptor has it. */
#define SYSTEM_DESCRIPTOR 1000

/*
 * The process ids of the pretend services.  They are above the largest id a
 * process can have, so they name no process even if a mock were lost.
 */
#define FIRST_SERVICE_PID 2000000001
#define SECOND_SERVICE_PID 2000000002

/* The most events of the system a case queues. */
#define EVENT_MAX 8

/* Writes the verdict of one check. */
#define CHECK(condition, text) \
	do { \
		if (!(condition)) { \
			printf("FAIL: %s (line %d)\n", (text), __LINE__); \
			failures++; \
		} \
	} while (0)

/* A signal handler, as signal() takes and returns it. */
typedef void (*test_handler)(int);

/* How many checks failed. */
static int failures;

/* Where the mock of pause returns to: init waits in pause once the kernel took its action. */
static jmp_buf paused_here;

/* The calls of kill, in order. */
static pid_t killed_pids[RECORD_MAX];
static int killed_signals[RECORD_MAX];
static int kill_count;

/* The calls of sigaction, in order. */
static int installed_signals[RECORD_MAX];
static test_handler installed_handlers[RECORD_MAX];
static int installed_flags[RECORD_MAX];
static int installed_mask_empty[RECORD_MAX];
static int installed_count;

/* The calls that would start a program. */
static int fork_count;
static int exec_count;

/* The actions asked of the system's device, and the syncs. */
static int poweroff_count;
static int other_action_count;
static int sync_count;

/*
 * What the next attempts at the action meet: 'o' the system's device does
 * not open, 'r' the kernel refuses the action; after the last, it is taken.
 * The device also opens to list the processes, before the first attempt.
 */
static const char *attempts_start;
static const char *attempts;
static int processes_listed;

/* How many attempts had been made when each sync came. */
static long sync_after[RECORD_MAX];

/* The errors init put into a message, in order. */
static int said_errors[RECORD_MAX];
static int said_count;

/* The system's events init has not read yet, and the time of the next one, in milliseconds. */
static struct system_event queued_events[EVENT_MAX];
static int queued_count;
static int queued_taken;
static uint64_t now_ms;

/* Whether the mark of a login screen or a desktop shown is there. */
static int mark_there;

static int test_kill(pid_t pid, int number);
static int test_open(const char *path, int flags, ...);
static int test_ioctl(int descriptor, unsigned long request, ...);
static int test_close(int descriptor);
static void test_sync(void);
static char *test_strerror(int number);
static unsigned test_sleep(unsigned seconds);
static int test_pause(void);
static pid_t test_waitpid(pid_t pid, int *status, int options);
static pid_t test_fork(void);
static int test_execv(const char *path, char *const arguments[]);
static int mask_is_empty(const sigset_t *mask);
static int test_sigaction(int number, const struct sigaction *action, struct sigaction *old_action);
static int test_unlink(const char *path);
static int test_mkdir(const char *path, mode_t mode);
static ssize_t test_read(int descriptor, void *buffer, size_t size);
static int test_access(const char *path, int mode);
static void reset(void);
static int installed(int number);
static void case_installed(void);
static void case_usr1(void);
static void case_others(void);
static void case_after_emergency(void);
static void case_no_disk(void);
static void run_attempts(const char *outcomes);
static void case_no_open(void);
static void case_refused(void);
static void case_mixed(void);
static void queue_event(uint32_t class_bit, uint32_t action, const char *subject);
static void queue_press(void);
static void queue_news(const char *subject);
static void button_reset(void);
static int answered(void);
static void case_button(void);
static void case_button_desktop(void);
static void case_button_wake(void);
static void case_button_release(void);
static void case_button_other_wake(void);
static void case_button_lost(void);

/* Records a kill and answers that it was delivered. */
static int
test_kill(
	pid_t pid,
	int number)
{
	/* Keeps the calls that fit the record; all of them are counted. */
	if (kill_count < RECORD_MAX) {
		killed_pids[kill_count] = pid;
		killed_signals[kill_count] = number;
	}
	kill_count++;

	/* Succeeded: the signal counts as delivered. */
	return 0;
}

/* Opens the system's device alone; every file on the disk is gone. */
static int
test_open(
	const char *path,
	int flags,
	...)
{
	int differs;

	(void)flags;

	/* The system's device is not on the disk, and an attempt may not get it. */
	differs = strcmp(path, "/dev/system");
	if (differs == 0) {
		if (processes_listed && *attempts == 'o') {
			attempts++;
			errno = ENXIO;
			return -1;
		}
		return SYSTEM_DESCRIPTOR;
	}

	/* Every other file answers as a lost disk does. */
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
	(void)descriptor;

	/* There is no process to list, so none is signalled. */
	if (request == (unsigned long)KERN_SYSTEM_GET_PROCESS) {
		processes_listed = 1;
		errno = ENOENT;
		return -1;
	}

	/* Counts the power-off apart from any other action. */
	if (request == (unsigned long)KERN_SYSTEM_POWEROFF)
		poweroff_count++;
	else
		other_action_count++;

	/* The kernel refuses an attempt while a volume cannot be written. */
	if (*attempts == 'r') {
		attempts++;
		errno = EBUSY;
		return -1;
	}

	/* Succeeded: the kernel took the action. */
	return 0;
}

/* Closes nothing. */
static int
test_close(
	int descriptor)
{
	(void)descriptor;
	return 0;
}

/* Counts the syncs, notes when they came, and disturbs errno as a call may. */
static void
test_sync(
	void)
{
	if (sync_count < RECORD_MAX)
		sync_after[sync_count] = attempts - attempts_start;
	sync_count++;
	errno = EPERM;
}

/* Records which error init says, in place of the words for it. */
static char *
test_strerror(
	int number)
{
	static char words[] = "error";

	if (said_count < RECORD_MAX)
		said_errors[said_count] = number;
	said_count++;
	return words;
}

/* Does not wait. */
static unsigned
test_sleep(
	unsigned seconds)
{
	(void)seconds;
	return 0;
}

/* Ends the shutdown under test, which would otherwise pause for ever. */
static int
test_pause(
	void)
{
	longjmp(paused_here, 1);
}

/* Finds no child. */
static pid_t
test_waitpid(
	pid_t pid,
	int *status,
	int options)
{
	(void)pid;
	(void)status;
	(void)options;
	errno = ECHILD;
	return -1;
}

/* Counts an attempt to start a process, and fails it. */
static pid_t
test_fork(
	void)
{
	fork_count++;
	errno = EAGAIN;
	return -1;
}

/* Counts an attempt to start a program, and fails it as a lost disk does. */
static int
test_execv(
	const char *path,
	char *const arguments[])
{
	(void)path;
	(void)arguments;
	exec_count++;
	errno = ENXIO;
	return -1;
}

/* Reports whether a signal mask has no signals set. */
static int
mask_is_empty(
	const sigset_t *mask)
{
	int signo;

	/* Checks every signal number the host defines. */
	for (signo = 1; signo < NSIG; signo++) {
		if (sigismember(mask, signo) == 1)
			return 0;
	}
	return 1;
}

/* Records a sigaction call without installing it. */
static int
test_sigaction(
	int number,
	const struct sigaction *action,
	struct sigaction *old_action)
{
	if (old_action != NULL)
		memset(old_action, 0, sizeof(*old_action));

	/* Keeps the calls that fit the record; all of them are counted. */
	if (action != NULL) {
		if (installed_count < RECORD_MAX) {
			installed_signals[installed_count] = number;
			installed_handlers[installed_count] = action->sa_handler;
			installed_flags[installed_count] = action->sa_flags;
			installed_mask_empty[installed_count] = mask_is_empty(&action->sa_mask);
		}
		installed_count++;
	}
	return 0;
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

/* Gives the next of the system's events; nothing else can be read. */
static ssize_t
test_read(
	int descriptor,
	void *buffer,
	size_t size)
{
	/* Only the system's device, by whole events, while one waits. */
	if (descriptor != SYSTEM_DESCRIPTOR || size != sizeof(queued_events[0]) || queued_taken == queued_count) {
		errno = EAGAIN;
		return -1;
	}

	/* The oldest event not read yet. */
	memcpy(buffer, &queued_events[queued_taken], size);
	queued_taken++;
	return (ssize_t)size;
}

/* Finds the mark of a login screen or a desktop shown when the case has put it there. */
static int
test_access(
	const char *path,
	int mode)
{
	int differs;

	(void)mode;

	/* No other file is there. */
	differs = strcmp(path, "/run/login-shown");
	if (differs == 0 && mark_there)
		return 0;
	errno = ENOENT;
	return -1;
}

#define kill test_kill
#define open test_open
#define ioctl test_ioctl
#define close test_close
#define sync test_sync
#define strerror test_strerror
#define sleep test_sleep
#define pause test_pause
#define waitpid test_waitpid
#define fork test_fork
#define execv test_execv
#define sigaction(number, action, old_action) test_sigaction((number), (action), (old_action))
#define unlink test_unlink
#define mkdir test_mkdir
#define read test_read
#define access test_access
#define main init_main

#ifndef INIT_MAIN_C
#define INIT_MAIN_C "userland/base/init/main.c"
#endif
#include INIT_MAIN_C

#undef main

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

/* Puts init's state and the records back to their first values. */
static void
reset(
	void)
{
	action_requested = INIT_ACTION_NONE;
	reload_requested = 0;
	emergency_requested = 0;
	emergency_noted = 0;
	services_stopping = 0;
	service_count = 0;
	memset(services, 0, sizeof(services));
	kill_count = 0;
	installed_count = 0;
	fork_count = 0;
	exec_count = 0;
	poweroff_count = 0;
	other_action_count = 0;
	sync_count = 0;
	attempts_start = "";
	attempts = attempts_start;
	processes_listed = 0;
	said_count = 0;
}

/* Reports whether install_signals gave the signal to init's handler. */
static int
installed(
	int number)
{
	int index;

	/* Looks through the recorded calls for the signal with init's handler, sa_flags == 0, and empty sa_mask. */
	for (index = 0; index < installed_count && index < RECORD_MAX; index++) {
		if (installed_signals[index] == number &&
		    installed_handlers[index] == signal_handler &&
		    installed_flags[index] == 0 &&
		    installed_mask_empty[index] == 1)
			return 1;
	}

	/* The signal was not taken. */
	return 0;
}

/* Init takes its five signals with one handler. */
static void
case_installed(
	void)
{
	int found;

	reset();
	install_signals();
	CHECK(installed_count == 5, "installed: five handlers");
	found = installed(SIGHUP);
	CHECK(found, "installed: SIGHUP");
	found = installed(SIGINT);
	CHECK(found, "installed: SIGINT");
	found = installed(SIGTERM);
	CHECK(found, "installed: SIGTERM");
	found = installed(SIGUSR1);
	CHECK(found, "installed: SIGUSR1");
	found = installed(SIGUSR2);
	CHECK(found, "installed: SIGUSR2");
	CHECK(kill_count == 0, "installed: no kill");
}

/* SIGUSR1 asks for a power-off, and is no emergency. */
static void
case_usr1(
	void)
{
	reset();
	signal_handler(SIGUSR1);
	CHECK(action_requested == INIT_ACTION_POWEROFF, "usr1: power-off");
	CHECK(emergency_requested == 0, "usr1: no emergency");
	CHECK(reload_requested == 0, "usr1: no reload");
	CHECK(kill_count == 0, "usr1: no kill");
}

/* The other signals keep their meanings. */
static void
case_others(
	void)
{
	reset();
	signal_handler(SIGINT);
	CHECK(action_requested == INIT_ACTION_REBOOT, "others: SIGINT reboots");
	CHECK(reload_requested == 0, "others: SIGINT reloads nothing");

	reset();
	signal_handler(SIGTERM);
	CHECK(action_requested == INIT_ACTION_HALT, "others: SIGTERM halts");
	CHECK(reload_requested == 0, "others: SIGTERM reloads nothing");

	reset();
	signal_handler(SIGHUP);
	CHECK(action_requested == INIT_ACTION_NONE, "others: SIGHUP stops nothing");
	CHECK(reload_requested == 1, "others: SIGHUP reloads");
	CHECK(kill_count == 0, "others: no kill");
}

/* Once the emergency began, no other signal changes what init does. */
static void
case_after_emergency(
	void)
{
	reset();
	signal_handler(SIGUSR2);
	CHECK(emergency_requested == 1, "after_emergency: emergency");
	CHECK(action_requested == INIT_ACTION_POWEROFF, "after_emergency: power-off");

	/* The action is cleared so that a later signal's write would show. */
	action_requested = INIT_ACTION_NONE;
	signal_handler(SIGUSR1);
	CHECK(action_requested == INIT_ACTION_NONE, "after_emergency: SIGUSR1 changes nothing");
	signal_handler(SIGINT);
	CHECK(action_requested == INIT_ACTION_NONE, "after_emergency: SIGINT changes nothing");
	signal_handler(SIGHUP);
	CHECK(reload_requested == 0, "after_emergency: SIGHUP reloads nothing");
	CHECK(kill_count == 0, "after_emergency: no kill");
}

/* A power-off reaches the kernel with every file gone and no program started. */
static void
case_no_disk(
	void)
{
	reset();

	/* Two running services, to be stopped in the reverse of their order. */
	strcpy(services[0].name, "first");
	services[0].pid = FIRST_SERVICE_PID;
	services[0].state = SERVICE_RUNNING;
	strcpy(services[1].name, "second");
	services[1].pid = SECOND_SERVICE_PID;
	services[1].state = SERVICE_RUNNING;
	service_count = 2;

	/* The shutdown never returns; it ends in the mock of pause. */
	if (setjmp(paused_here) == 0)
		shutdown_system(INIT_ACTION_POWEROFF);

	CHECK(poweroff_count == 1, "no_disk: one power-off asked of the kernel");
	CHECK(other_action_count == 0, "no_disk: no other action");
	CHECK(sync_count == 0, "no_disk: the kernel writes the volumes out, not init");
	CHECK(fork_count == 0, "no_disk: no fork");
	CHECK(exec_count == 0, "no_disk: no program");

	/* The services are stopped in the reverse of their order. */
	CHECK(kill_count == 2, "no_disk: one signal for each service");
	CHECK(killed_pids[0] == SECOND_SERVICE_PID, "no_disk: the last service first");
	CHECK(killed_signals[0] == SIGTERM, "no_disk: SIGTERM to it");
	CHECK(killed_pids[1] == FIRST_SERVICE_PID, "no_disk: the first service next");
	CHECK(killed_signals[1] == SIGTERM, "no_disk: SIGTERM to it too");
	CHECK(services[0].state == SERVICE_STOPPED, "no_disk: the first service stopped");
	CHECK(services[1].state == SERVICE_STOPPED, "no_disk: the second service stopped");
}

/* Runs a power-off whose first attempts meet what the string says, until the kernel takes it. */
static void
run_attempts(
	const char *outcomes)
{
	reset();
	attempts_start = outcomes;
	attempts = outcomes;

	/* The shutdown never returns; it ends in the mock of pause. */
	if (setjmp(paused_here) == 0)
		shutdown_system(INIT_ACTION_POWEROFF);
}

/* While the system's device does not open, init writes the volumes out itself before each new try. */
static void
case_no_open(
	void)
{
	run_attempts("ooo");
	CHECK(poweroff_count == 1, "no_open: the power-off reaches the kernel in the end");
	CHECK(sync_count == 3, "no_open: a sync after each failed open");
	CHECK(said_count == 3, "no_open: each failure said");
	CHECK(said_errors[0] == ENXIO, "no_open: the error of the first open");
	CHECK(said_errors[1] == ENXIO, "no_open: the error of the second open");
	CHECK(said_errors[2] == ENXIO, "no_open: the error of the third open");
}

/* A refusal is the kernel's write-out failing, so init syncs no more of its own. */
static void
case_refused(
	void)
{
	run_attempts("rrr");
	CHECK(poweroff_count == 4, "refused: asked again after each refusal");
	CHECK(sync_count == 0, "refused: no sync");
	CHECK(said_count == 3, "refused: each refusal said");
	CHECK(said_errors[0] == EBUSY, "refused: the error of the kernel");
}

/* Whether a try syncs depends on its own open, not on the one before. */
static void
case_mixed(
	void)
{
	run_attempts("ro");
	CHECK(poweroff_count == 2, "mixed ro: two requests");
	CHECK(sync_count == 1, "mixed ro: one sync");
	CHECK(sync_after[0] == 2, "mixed ro: after the open that failed");

	run_attempts("or");
	CHECK(poweroff_count == 2, "mixed or: two requests");
	CHECK(sync_count == 1, "mixed or: one sync");
	CHECK(sync_after[0] == 1, "mixed or: after the open that failed");
}

/* Queues one event of the system for init, at the present time of the case. */
static void
queue_event(
	uint32_t class_bit,
	uint32_t action,
	const char *subject)
{
	struct system_event *event;

	/* An event past the queue would make the case mean something else. */
	CHECK(queued_count < EVENT_MAX, "the case's events fit the queue");
	if (queued_count >= EVENT_MAX)
		return;

	/* The event as the kernel posts it. */
	event = &queued_events[queued_count];
	memset(event, 0, sizeof(*event));
	event->size = sizeof(*event);
	event->class_bit = class_bit;
	event->action = action;
	event->time_ns = now_ms * 1000000U;
	strncpy(event->subject, subject, sizeof(event->subject) - 1U);
	queued_count++;
}

/* Queues a press of the power button. */
static void
queue_press(
	void)
{
	queue_event(KERN_SYSTEM_EVENT_POWER, KERN_SYSTEM_EVENT_PRESS, "power-button");
}

/* Queues the news of a sleep. */
static void
queue_news(
	const char *subject)
{
	queue_event(KERN_SYSTEM_EVENT_POWER, KERN_SYSTEM_EVENT_CHANGE, subject);
}

/* Starts a case of the power button: the text console, long after the case before, whose sleep is over. */
static void
button_reset(
	void)
{
	reset();
	power_button_descriptor = SYSTEM_DESCRIPTOR;
	mark_there = 0;

	/* Nothing but the end of a sleep has come since then. */
	queued_count = 0;
	queued_taken = 0;
	now_ms += 100000U;
	queue_news("sleep.end");
	answer_power_button();
	action_requested = INIT_ACTION_NONE;
	queued_count = 0;
	queued_taken = 0;
	now_ms += 100000U;
}

/* Lets init's loop look at the button once, and tells whether init then turns the power off. */
static int
answered(
	void)
{
	int action;

	/* One round of the loop, which reads all there is. */
	answer_power_button();
	CHECK(queued_taken == queued_count, "button: every event read");
	queued_count = 0;
	queued_taken = 0;

	/* What it asked for, cleared for the next round. */
	action = action_requested;
	action_requested = INIT_ACTION_NONE;
	return action == INIT_ACTION_POWEROFF;
}

/* On the text console a short press turns the power off, and nothing else of the class does. */
static void
case_button(
	void)
{
	button_reset();
	CHECK(!answered(), "button: nothing without a press");
	queue_press();
	CHECK(answered(), "button: a press turns the power off");
	queue_event(KERN_SYSTEM_EVENT_POWER, KERN_SYSTEM_EVENT_PRESS, "sleep-button");
	CHECK(!answered(), "button: the sleep button does not");

	/* A reboot under way is not changed. */
	action_requested = INIT_ACTION_REBOOT;
	queue_press();
	answer_power_button();
	CHECK(action_requested == INIT_ACTION_REBOOT, "button: a reboot under way stays one");
}

/* A press the desktop answers is not init's, then or later. */
static void
case_button_desktop(
	void)
{
	button_reset();
	services[0].desktop = 1;
	services[0].enabled = 1;
	services[0].state = SERVICE_RUNNING;
	service_count = 1;
	mark_there = 1;
	queue_press();
	CHECK(!answered(), "button_desktop: the desktop has the press");

	/* The machine is woken under the desktop, which then ends. */
	queue_news("sleep.begin");
	queue_press();
	CHECK(!answered(), "button_desktop: nor the press that woke the machine");
	mark_there = 0;
	queue_news("sleep.end");
	CHECK(!answered(), "button_desktop: nothing is left of them for the console");
	now_ms += 2000U;
	queue_press();
	CHECK(answered(), "button_desktop: a press on the console turns the power off");
}

/* The press that wakes the machine does not turn the power off, however init comes to read it. */
static void
case_button_wake(
	void)
{
	/* All of the sleep read at once, as init was frozen meanwhile. */
	button_reset();
	queue_news("sleep.begin");
	now_ms += 60000U;
	queue_press();
	now_ms += 1500U;
	queue_news("sleep.end");
	CHECK(!answered(), "button_wake: the press that woke the machine");
	now_ms += 2000U;
	queue_press();
	CHECK(answered(), "button_wake: a new press turns the power off");

	/* Init reads the press before the end of the sleep is told. */
	button_reset();
	queue_news("sleep.begin");
	CHECK(!answered(), "button_wake: the beginning alone");
	queue_press();
	CHECK(!answered(), "button_wake: the press read before the end");
	queue_news("sleep.end");
	CHECK(!answered(), "button_wake: the end alone");

	/* A sleep given up ends as well. */
	button_reset();
	queue_news("sleep.begin");
	queue_news("sleep.failed");
	now_ms += 2000U;
	queue_press();
	CHECK(answered(), "button_wake: a press after a sleep given up");
}

/* The release of the press that woke the machine, told as a press, does not turn the power off. */
static void
case_button_release(
	void)
{
	/* Let go once the screen is lit. */
	button_reset();
	queue_news("sleep.begin");
	now_ms += 60000U;
	queue_press();
	now_ms += 3000U;
	queue_news("sleep.end");
	now_ms += 1999U;
	queue_press();
	CHECK(!answered(), "button_release: the release just after the sleep");
	now_ms += 1U;
	queue_press();
	CHECK(answered(), "button_release: a press two seconds after the sleep");

	/* Let go while the machine was still waking. */
	button_reset();
	queue_news("sleep.begin");
	queue_press();
	queue_press();
	queue_news("sleep.end");
	CHECK(!answered(), "button_release: the release during the sleep");
}

/* After a wake that was not told as a press, only the time just after the sleep is passed over. */
static void
case_button_other_wake(
	void)
{
	/* The button woke the machine, and only its release is told. */
	button_reset();
	queue_news("sleep.begin");
	now_ms += 60000U;
	queue_news("sleep.end");
	now_ms += 300U;
	queue_press();
	CHECK(!answered(), "button_other_wake: a release alone after the sleep");

	/* The lid or a key woke it: the first press after that time counts. */
	button_reset();
	queue_news("sleep.begin");
	now_ms += 60000U;
	queue_news("sleep.end");
	now_ms += 2000U;
	queue_press();
	CHECK(answered(), "button_other_wake: the first press after the sleep");
}

/* When events were lost, the button is not left unheard for the end of a sleep that does not come. */
static void
case_button_lost(
	void)
{
	button_reset();
	queue_news("sleep.begin");
	CHECK(!answered(), "button_lost: the beginning");
	queue_event(KERN_SYSTEM_EVENT_OVERFLOW, KERN_SYSTEM_EVENT_CHANGE, "overflow");
	queue_press();
	CHECK(answered(), "button_lost: a press after the loss");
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
	case_installed();
	case_usr1();
	case_others();
	case_after_emergency();
	case_no_disk();
	case_no_open();
	case_refused();
	case_mixed();
	case_button();
	case_button_desktop();
	case_button_wake();
	case_button_release();
	case_button_other_wake();
	case_button_lost();

	/* Reports the failed checks. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}
