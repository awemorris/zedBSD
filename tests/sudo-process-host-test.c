/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what sudo does about its own process (process.c): the order of
 * the calls that make it safe, the change to the target's IDs and the last
 * settings before the command, and that a failed step stops there.  The system
 * calls are this file's, which note each call in turn and fail the one the
 * test names.  The expected values are worked out from the rules.
 *
 * Built by tests/sudo-host-test.sh with tests' stand-in header.
 */

#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <uapi/system.h>
#include <unistd.h>

#define CHECK(condition) check((condition) != 0, __LINE__, #condition)
#define CHECK_TEXT(actual, expected) check_text((actual), (expected), __LINE__)

#define TEST_KERNEL_MAX		1024U

extern char **environ;

static int checks;
static int failures;

/* What the calls answer. */
static const char *fail_call;		/* the call, as noted, that fails with EIO */
static uid_t test_effective;
static rlim_t test_descriptors_most;	/* the kernel's largest NOFILE */
static int test_retake;			/* setuid(0) after a change succeeds */
static int test_closed_descriptor;	/* this one of 0 to 2 is closed, or -1 */
static int test_answer_pid;		/* the pid the process list answers about */

/* What was called. */
static char calls[4096];
static void (*handlers[NSIG])(int);
static uid_t current_uid;
static struct rlimit limits[6];

static const int resources[] = { RLIMIT_FSIZE, RLIMIT_CPU, RLIMIT_DATA, RLIMIT_NOFILE, RLIMIT_STACK, RLIMIT_AS };
static const char *const resource_names[] = { "FSIZE", "CPU", "DATA", "NOFILE", "STACK", "AS" };

static void check(int good, int line, const char *text);
static void check_text(const char *actual, const char *expected, int line);
static int note(const char *format, ...);
static void reset(void);
static int resource_index(int resource);
static const char *limit_text(rlim_t value);
static void test_prepare(void);
static void test_prepare_failures(void);
static void test_become(void);
static void test_before_exec(void);
static void test_terminal(void);

int
main(void)
{
	test_prepare();
	test_prepare_failures();
	test_become();
	test_before_exec();
	test_terminal();
	printf("sudo-process-host-test: %d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("sudo-process-host-test: FAIL\n");
		return 1;
	}
	printf("sudo-process-host-test: PASS\n");
	return 0;
}

static void
check(int good, int line, const char *text)
{
	checks++;
	if (!good) {
		failures++;
		printf("FAIL line %d: %s\n  calls: %s\n", line, text, calls);
	}
}

static void
check_text(const char *actual, const char *expected, int line)
{
	checks++;
	if (strcmp(actual, expected) != 0) {
		failures++;
		printf("FAIL line %d: got '%s'\n  expected '%s'\n", line, actual, expected);
	}
}

/* Notes a call, a ';' between.  Returns 1 when this one is to fail, with errno set. */
static int
note(const char *format, ...)
{
	char call[256];
	va_list list;
	size_t used;

	va_start(list, format);
	(void)vsnprintf(call, sizeof(call), format, list);
	va_end(list);
	used = strlen(calls);
	(void)snprintf(calls + used, sizeof(calls) - used, "%s%s", used == 0U ? "" : ";", call);
	if (fail_call != NULL && strcmp(call, fail_call) == 0) {
		errno = EIO;
		return 1;
	}
	return 0;
}

/* The caller's limits: none of sudo's least met but the address space. */
static void
reset(void)
{
	static const struct rlimit caller_limits[6] = {
		{ 0, 100 },
		{ 10, 20 },
		{ 1000, 2000 },
		{ 64, 128 },
		{ 4U * 1024U * 1024U, 64U * 1024U * 1024U },
		{ RLIM_INFINITY, RLIM_INFINITY }
	};

	memcpy(limits, caller_limits, sizeof(limits));
	calls[0] = '\0';
	memset(handlers, 0, sizeof(handlers));
	fail_call = NULL;
	test_effective = 0;
	test_descriptors_most = TEST_KERNEL_MAX;
	test_retake = 0;
	test_closed_descriptor = -1;
	test_answer_pid = 500;
	current_uid = 0;
}

/* The order of a safe start, its results and what the caller is noted as. */
static void
test_prepare(void)
{
	static char *environment[] = { "A=1", "IFS=x", NULL };
	struct sudo_caller caller;
	char **saved;
	int number;
	int error;

	reset();
	saved = environ;
	environ = environment;
	error = process_prepare(&caller);
	CHECK(error == 0);
	CHECK(environ != environment && environ[0] == NULL);
	CHECK(caller.environment == environment);
	environ = saved;
	CHECK_TEXT(calls,
	    "getgroups;umask 077;getrlimit FSIZE;getrlimit CPU;getrlimit DATA;getrlimit NOFILE;getrlimit STACK;getrlimit AS;"
	    "setresuid 0 0 0;"
	    "setrlimit NOFILE 1024 1024;setrlimit NOFILE 2048 2048;closefrom 3;"
	    "setitimer 0;setitimer 1;setitimer 2;signals;sigprocmask;"
	    "setrlimit FSIZE inf inf;setrlimit CPU inf inf;setrlimit DATA inf inf;setrlimit NOFILE 256 256;"
	    "setrlimit STACK 8388608 67108864;setrlimit AS inf inf;open /dev/system;ioctl;close");
	CHECK(caller.uid == 1000 && caller.gid == 1001 && caller.mask == 022);
	CHECK(caller.session_group_count == 2 && caller.session_groups[0] == 1001 && caller.session_groups[1] == 82);
	CHECK(caller.terminal == 0x8803U && caller.session == 77 && caller.parent == 498);
	CHECK(caller.terminal_error == 0);
	CHECK(handlers[SIGPIPE] == SIG_IGN);
	for (number = 1; number < NSIG; number++) {
		if (number != SIGPIPE)
			CHECK(handlers[number] == SIG_DFL);
	}

	/* A kernel that takes more descriptors is asked for more, up to 65536. */
	reset();
	test_descriptors_most = 4096;
	CHECK(process_prepare(&caller) == 0);
	environ = saved;
	CHECK(strstr(calls, "setrlimit NOFILE 1024 1024;setrlimit NOFILE 2048 2048;setrlimit NOFILE 4096 4096;"
	    "setrlimit NOFILE 8192 8192;closefrom 3") != NULL);
	reset();
	test_descriptors_most = (rlim_t)1 << 30;
	CHECK(process_prepare(&caller) == 0);
	environ = saved;
	CHECK(strstr(calls, "setrlimit NOFILE 65536 65536;closefrom 3") != NULL);

	/* A closed standard descriptor gets /dev/null. */
	reset();
	test_closed_descriptor = 1;
	CHECK(process_prepare(&caller) == 0);
	environ = saved;
	CHECK(strncmp(calls, "open /dev/null;getgroups;", 25) == 0);

	/* One that cannot be opened refuses, before anything else. */
	reset();
	test_closed_descriptor = 2;
	fail_call = "open /dev/null";
	CHECK(process_prepare(&caller) == EIO);
	environ = saved;
	CHECK_TEXT(calls, "open /dev/null");

	/* An answer about another process is not believed. */
	reset();
	test_answer_pid = 501;
	CHECK(process_prepare(&caller) == 0);
	environ = saved;
	CHECK(caller.terminal == 0U && caller.session == 0 && caller.parent == 0);
	CHECK(caller.terminal_error == EIO);

	/* A kernel that cannot be asked: none, and why. */
	reset();
	fail_call = "open /dev/system";
	CHECK(process_prepare(&caller) == 0);
	environ = saved;
	CHECK(caller.terminal == 0U && caller.terminal_error == EIO);
	reset();
	fail_call = "ioctl";
	CHECK(process_prepare(&caller) == 0);
	environ = saved;
	CHECK(caller.terminal == 0U && caller.terminal_error == EIO);
}

/* Without root nothing is done; a step that fails stops there. */
static void
test_prepare_failures(void)
{
	static const char *const steps[] = {
		"getgroups",
		"getrlimit CPU",
		"setresuid 0 0 0",
		"setrlimit NOFILE 1024 1024",
		"closefrom 3",
		"setitimer 1",
		"sigprocmask",
		"setrlimit FSIZE inf inf",
		"setrlimit NOFILE 256 256",
		"setrlimit AS inf inf"
	};
	static char *environment[] = { "A=1", NULL };
	struct sudo_caller caller;
	char **saved;
	size_t length;
	size_t index;
	int error;

	saved = environ;
	reset();
	test_effective = 1000;
	environ = environment;
	CHECK(process_prepare(&caller) == EPERM);
	CHECK(environ == environment);
	environ = saved;
	CHECK(strstr(calls, "setresuid") == NULL && strstr(calls, "setrlimit") == NULL);

	for (index = 0; index < sizeof(steps) / sizeof(steps[0]); index++) {
		reset();
		fail_call = steps[index];
		environ = environment;
		error = process_prepare(&caller);
		environ = saved;
		CHECK(error == EIO);
		length = strlen(calls);
		CHECK(length >= strlen(steps[index]) && strcmp(calls + length - strlen(steps[index]), steps[index]) == 0);
	}
}

/* Groups, group, user, and no way back. */
static void
test_become(void)
{
	static const char *const steps[] = { "setgroups 3 44 10 1000", "setgid 44", "setuid 1000" };
	struct sudo_caller caller;
	struct sudo_target target;
	size_t index;

	memset(&caller, 0, sizeof(caller));
	memset(&target, 0, sizeof(target));
	target.uid = 1000;
	target.gid = 44;
	target.groups[0] = 44;
	target.groups[1] = 10;
	target.groups[2] = 1000;
	target.group_count = 3U;
	reset();
	CHECK(process_become(&caller, &target) == 0);
	CHECK_TEXT(calls, "setgroups 3 44 10 1000;setgid 44;setuid 1000;setuid 0");

	for (index = 0; index < sizeof(steps) / sizeof(steps[0]); index++) {
		reset();
		fail_call = steps[index];
		CHECK(process_become(&caller, &target) == EIO);
		CHECK(strcmp(calls + strlen(calls) - strlen(steps[index]), steps[index]) == 0);
	}

	/* A way back to root is a failure. */
	reset();
	test_retake = 1;
	CHECK(process_become(&caller, &target) == EPERM);

	/* root has nothing to check. */
	target.uid = 0;
	reset();
	CHECK(process_become(&caller, &target) == 0);
	CHECK_TEXT(calls, "setgroups 3 44 10 1000;setgid 44;setuid 0");
}

/* The umask with others not writing, default signals, three descriptors. */
static void
test_before_exec(void)
{
	struct sudo_caller caller;
	int number;

	memset(&caller, 0, sizeof(caller));
	reset();
	process_before_exec(&caller);
	CHECK_TEXT(calls, "umask 022;signals;sigprocmask;closefrom 3");
	for (number = 1; number < NSIG; number++)
		CHECK(handlers[number] == SIG_DFL);
	caller.mask = 077;
	reset();
	process_before_exec(&caller);
	CHECK(strncmp(calls, "umask 077;", 10) == 0);
}

/* The controlling terminal's name for the log. */
static void
test_terminal(void)
{
	struct sudo_caller caller;
	char name[64];

	memset(&caller, 0, sizeof(caller));
	reset();
	process_terminal_name(&caller, name, sizeof(name));
	CHECK_TEXT(name, "none");
	caller.terminal = 0x8803U;
	process_terminal_name(&caller, name, sizeof(name));
	CHECK_TEXT(name, "/dev/pts/3");
	caller.terminal = 0x8809U;
	process_terminal_name(&caller, name, sizeof(name));
	CHECK_TEXT(name, "#34825");
}

/* The stand-ins. */

uid_t
test_getuid(void)
{
	return 1000;
}

gid_t
test_getgid(void)
{
	return 1001;
}

uid_t
test_geteuid(void)
{
	return test_effective;
}

int
test_getgroups(int size, gid_t *list)
{
	if (note("getgroups"))
		return -1;
	if (size < 2)
		return -1;
	list[0] = 1001;
	list[1] = 82;
	return 2;
}

mode_t
test_umask(mode_t mask)
{
	(void)note("umask %03o", (unsigned)mask);
	return 022;
}

int
test_setresuid(uid_t real, uid_t effective, uid_t saved)
{
	if (note("setresuid %u %u %u", (unsigned)real, (unsigned)effective, (unsigned)saved))
		return -1;
	return 0;
}

int
test_setgroups(size_t count, const gid_t *list)
{
	char text[128];
	size_t index;

	text[0] = '\0';
	for (index = 0; index < count; index++)
		(void)snprintf(text + strlen(text), sizeof(text) - strlen(text), " %u", (unsigned)list[index]);
	if (note("setgroups %u%s", (unsigned)count, text))
		return -1;
	return 0;
}

int
test_setgid(gid_t gid)
{
	if (note("setgid %u", (unsigned)gid))
		return -1;
	return 0;
}

int
test_setuid(uid_t uid)
{
	if (note("setuid %u", (unsigned)uid))
		return -1;
	if (uid == 0 && current_uid != 0 && !test_retake) {
		errno = EPERM;
		return -1;
	}
	current_uid = uid;
	return 0;
}

int
test_fcntl(int descriptor, int command, ...)
{
	(void)command;
	if (descriptor == test_closed_descriptor) {
		errno = EBADF;
		return -1;
	}
	return 0;
}

int
test_open(const char *path, int flags, ...)
{
	/* A closed standard descriptor is opened for reading and writing. */
	if (strcmp(path, "/dev/null") == 0)
		CHECK(flags == O_RDWR);
	if (note("open %s", path))
		return -1;
	return 7;
}

int
test_close(int descriptor)
{
	CHECK(descriptor == 7);
	(void)note("close");
	return 0;
}

int
test_ioctl(int descriptor, unsigned long request, ...)
{
	struct process_info *info;
	va_list list;

	CHECK(descriptor == 7);
	CHECK(request == (unsigned long)KERN_SYSTEM_GET_PROCESS);
	va_start(list, request);
	info = va_arg(list, struct process_info *);
	va_end(list);
	if (note("ioctl"))
		return -1;
	CHECK(info->pid == 499);
	info->pid = test_answer_pid;
	info->version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	info->struct_size = sizeof(*info);
	info->has_controlling_terminal = 0x8803U;
	info->session = 77;
	info->ppid = 498;
	return 0;
}

static int
resource_index(int resource)
{
	int index;

	for (index = 0; index < 6; index++) {
		if (resources[index] == resource)
			return index;
	}
	CHECK(0);
	return 0;
}

static const char *
limit_text(rlim_t value)
{
	static char texts[2][32];
	static int turn;

	if (value == RLIM_INFINITY)
		return "inf";
	turn = !turn;
	(void)snprintf(texts[turn], sizeof(texts[turn]), "%llu", (unsigned long long)value);
	return texts[turn];
}

int
test_getrlimit(int resource, struct rlimit *limit)
{
	int index;

	index = resource_index(resource);
	if (note("getrlimit %s", resource_names[index]))
		return -1;
	*limit = limits[index];
	return 0;
}

int
test_setrlimit(int resource, const struct rlimit *limit)
{
	const char *current;
	const char *most;
	int index;

	index = resource_index(resource);
	current = limit_text(limit->rlim_cur);
	most = limit_text(limit->rlim_max);
	if (note("setrlimit %s %s %s", resource_names[index], current, most))
		return -1;
	if (resource == RLIMIT_NOFILE && limit->rlim_max > test_descriptors_most) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}

int
test_closefrom(int low)
{
	if (note("closefrom %d", low))
		return -1;
	return 0;
}

int
test_setitimer(int which, const struct itimerval *value, struct itimerval *old)
{
	CHECK(old == NULL);
	CHECK(value->it_value.tv_sec == 0 && value->it_value.tv_usec == 0);
	if (note("setitimer %d", which))
		return -1;
	return 0;
}

int
test_sigaction(int number, const struct sigaction *action, struct sigaction *old)
{
	CHECK(old == NULL);
	if (number == 1)
		(void)note("signals");
	handlers[number] = action->sa_handler;
	return 0;
}

int
test_sigprocmask(int how, const sigset_t *set, sigset_t *old)
{
	CHECK(how == SIG_SETMASK && old == NULL);
	CHECK(sigismember(set, SIGINT) == 0 && sigismember(set, SIGTERM) == 0);
	if (note("sigprocmask"))
		return -1;
	return 0;
}

int
test_fstat(int descriptor, struct stat *status)
{
	memset(status, 0, sizeof(*status));
	if (descriptor == 0) {
		status->st_mode = S_IFREG;
		return 0;
	}
	status->st_mode = S_IFCHR;
	status->st_rdev = 0x8803U;
	return 0;
}

int
test_isatty(int descriptor)
{
	return descriptor == 2;
}

char *
test_ttyname(int descriptor)
{
	CHECK(descriptor == 2);
	return "/dev/pts/3";
}

pid_t
test_getpid(void)
{
	return 500;
}
