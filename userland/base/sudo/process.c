/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What sudo does about its own process: a safe state before it reads anything
 * of the caller's, the change to the target's IDs, and the last settings before
 * the command.
 *
 * The program is set-user-ID root, so the caller's process gives it a user ID,
 * an environment, descriptors, timers, signal settings and resource limits
 * that must not reach a command run as another user.  With all three user IDs
 * root the caller can neither signal nor trace it any more.
 */

#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <uapi/system.h>
#include <unistd.h>

/* The kernel's largest number of descriptors of one process (KERN_OPEN_MAX), and how far a larger one is looked for. */
#define PROCESS_DESCRIPTORS_KERNEL	1024U
#define PROCESS_DESCRIPTORS_MOST	65536U

/* The least the command's limits are: descriptors, stack and address space. */
#define PROCESS_DESCRIPTORS_LEAST	256U
#define PROCESS_STACK_LEAST		(8U * 1024U * 1024U)
#define PROCESS_ADDRESS_LEAST		(256U * 1024U * 1024U)

/* The bits of the umask every command gets besides the caller's. */
#define PROCESS_MASK_ADDED		022U

/* A limit the command keeps, and the least it is raised to. */
struct process_limit {
	int resource;
	rlim_t least;
	struct rlimit value;	/* the caller's, read before anything changed */
};

/* The limits set before anything is read; RLIMIT_CORE and RLIMIT_MEMLOCK are left as they are. */
static struct process_limit process_limits[] = {
	{ RLIMIT_FSIZE, RLIM_INFINITY, { 0, 0 } },
	{ RLIMIT_CPU, RLIM_INFINITY, { 0, 0 } },
	{ RLIMIT_DATA, RLIM_INFINITY, { 0, 0 } },
	{ RLIMIT_NOFILE, PROCESS_DESCRIPTORS_LEAST, { 0, 0 } },
	{ RLIMIT_STACK, PROCESS_STACK_LEAST, { 0, 0 } },
	{ RLIMIT_AS, PROCESS_ADDRESS_LEAST, { 0, 0 } }
};

/* sudo's own environment: nothing, so that the library reads none of the caller's. */
static char *process_empty_environment[1];

extern char **environ;

static int process_standard_descriptors(void);
static int process_read_limits(void);
static int process_close_descriptors(void);
static int process_stop_timers(void);
static int process_default_signals(int ignore_pipe);
static int process_set_limits(void);
static void process_terminal(struct sudo_caller *caller);

/*
 * Puts sudo into a safe state before anything else and notes its caller.
 */
int
process_prepare(
	struct sudo_caller *caller)
{
	uid_t effective;
	int count;
	int error;

	/* Descriptors 0 to 2 open, so that no file sudo opens stands for one of them. */
	error = process_standard_descriptors();
	if (error != 0)
		return error;

	/* The caller, as the kernel says, before anything is changed. */
	memset(caller, 0, sizeof(*caller));
	caller->uid = getuid();
	caller->gid = getgid();
	count = getgroups(NGROUPS_MAX, caller->session_groups);
	if (count < 0)
		return errno;

	/* The caller's groups are kept for the checks. */
	caller->session_group_count = count;
	caller->mask = umask(077);
	error = process_read_limits();
	if (error != 0)
		return error;

	/* Installed set-user-ID root, or it can do nothing. */
	effective = geteuid();
	if (effective != 0)
		return EPERM;

	/* All three user IDs root: the caller cannot signal or trace sudo now. */
	error = setresuid(0, 0, 0);
	if (error != 0)
		return errno;

	/* The environment kept aside, and none of it in sudo's own. */
	caller->environment = environ;
	environ = process_empty_environment;

	/* No descriptor, timer or signal setting of the caller's. */
	error = process_close_descriptors();
	if (error != 0)
		return error;

	/* No alarm of the caller's waiting. */
	error = process_stop_timers();
	if (error != 0)
		return error;

	/* Every signal at its default, a closed pipe ignored. */
	error = process_default_signals(1);
	if (error != 0)
		return error;

	/* The limits, now that root may raise them. */
	error = process_set_limits();
	if (error != 0)
		return error;

	/* The terminal, the session and the parent, for the log and the memory. */
	process_terminal(caller);

	/* Succeeded: sudo may read the command line and the files. */
	return 0;
}

/*
 * Changes to the target's groups, group and user.
 */
int
process_become(
	const struct sudo_caller *caller,
	const struct sudo_target *target)
{
	int error;

	/* The caller's own supplementary groups are replaced, not kept. */
	(void)caller;
	error = setgroups(target->group_count, target->groups);
	if (error != 0)
		return errno;

	/* The group. */
	error = setgid(target->gid);
	if (error != 0)
		return errno;

	/* The user, last: the two before need root. */
	error = setuid(target->uid);
	if (error != 0)
		return errno;

	/* A target other than root must not be able to take root back. */
	if (target->uid != 0) {
		error = setuid(0);
		if (error == 0)
			return EPERM;
	}

	/* Succeeded: the process is the target's. */
	return 0;
}

/*
 * The last settings before the command.
 */
void
process_before_exec(
	const struct sudo_caller *caller)
{
	/* The caller's umask, never letting others write. */
	(void)umask(caller->mask | PROCESS_MASK_ADDED);

	/* Every signal at its default and none held, a closed pipe too. */
	(void)process_default_signals(0);

	/* Only the three standard descriptors pass on. */
	(void)closefrom(3);
}

/*
 * Writes the name of the caller's controlling terminal for the log.
 */
void
process_terminal_name(
	const struct sudo_caller *caller,
	char *name,
	size_t size)
{
	struct stat status;
	char *node;
	int descriptor;
	int terminal;
	int error;
	int character;

	/* No controlling terminal. */
	if (caller->terminal == 0U) {
		(void)snprintf(name, size, "none");
		return;
	}

	/* The node of the first standard descriptor that is that terminal. */
	for (descriptor = 0; descriptor <= 2; descriptor++) {
		error = fstat(descriptor, &status);
		if (error != 0)
			continue;

		/* A terminal's node only. */
		character = S_ISCHR(status.st_mode);
		if (!character || (uint32_t)status.st_rdev != caller->terminal)
			continue;

		/* Only a terminal has a name to give. */
		terminal = isatty(descriptor);
		if (!terminal)
			continue;

		/* Its name, when it has one. */
		node = ttyname(descriptor);
		if (node == NULL)
			continue;

		/* Its node. */
		(void)snprintf(name, size, "%s", node);
		return;
	}

	/* The terminal is not on 0 to 2: its number. */
	(void)snprintf(name, size, "#%u", (unsigned)caller->terminal);
}

/* Opens /dev/null on each of descriptors 0 to 2 that is closed.  Returns 0, or an errno value. */
static int
process_standard_descriptors(void)
{
	int descriptor;
	int flags;
	int index;

	/* Each of the three; the lowest free number is the one opened. */
	for (index = 0; index <= 2; index++) {
		flags = fcntl(index, F_GETFD);
		if (flags != -1)
			continue;

		/* The lowest free number takes it. */
		descriptor = open("/dev/null", O_RDWR);
		if (descriptor < 0)
			return errno;
	}

	/* Succeeded: all three are open. */
	return 0;
}

/* Reads the caller's limits, to raise them later.  Returns 0, or an errno value. */
static int
process_read_limits(void)
{
	size_t index;
	int error;

	/* Each limit sudo sets. */
	for (index = 0; index < sizeof(process_limits) / sizeof(process_limits[0]); index++) {
		error = getrlimit(process_limits[index].resource, &process_limits[index].value);
		if (error != 0)
			return errno;
	}

	/* Succeeded: all are read. */
	return 0;
}

/*
 * Closes every descriptor from 3 on.  The library's closefrom closes up to the
 * soft limit of the descriptors, which the caller may have lowered below ones
 * it left open, so the limit is first raised to the kernel's largest (and on,
 * doubling, as long as the kernel takes more).  The later limits put it back.
 * Returns 0, or an errno value.
 */
static int
process_close_descriptors(void)
{
	struct rlimit limit;
	rlim_t most;
	int error;

	/* The kernel's largest, which root may always set. */
	limit.rlim_cur = PROCESS_DESCRIPTORS_KERNEL;
	limit.rlim_max = PROCESS_DESCRIPTORS_KERNEL;
	error = setrlimit(RLIMIT_NOFILE, &limit);
	if (error != 0)
		return errno;

	/* A kernel with a larger one takes it; the first refusal ends the search. */
	for (most = PROCESS_DESCRIPTORS_KERNEL * 2U; most <= PROCESS_DESCRIPTORS_MOST; most *= 2U) {
		limit.rlim_cur = most;
		limit.rlim_max = most;
		error = setrlimit(RLIMIT_NOFILE, &limit);
		if (error != 0)
			break;
	}

	/* Nothing from 3 on stays. */
	error = closefrom(3);
	if (error != 0)
		return errno;

	/* Succeeded: only 0 to 2 are open. */
	return 0;
}

/* Stops the caller's interval timers, which a set-user-ID program keeps across its exec.  Returns 0 or errno. */
static int
process_stop_timers(void)
{
	static const int timers[] = { ITIMER_REAL, ITIMER_VIRTUAL, ITIMER_PROF };
	struct itimerval none;
	size_t index;
	int error;

	/* A zero timer is no timer. */
	memset(&none, 0, sizeof(none));
	for (index = 0; index < sizeof(timers) / sizeof(timers[0]); index++) {
		error = setitimer(timers[index], &none, NULL);
		if (error != 0)
			return errno;
	}

	/* Succeeded: none is left. */
	return 0;
}

/* Puts every signal at its default, or SIGPIPE ignored, and holds none.  Returns 0 or errno. */
static int
process_default_signals(
	int ignore_pipe)
{
	struct sigaction action;
	sigset_t none;
	int number;
	int error;

	/* Each signal; the ones that cannot be changed refuse, which changes nothing. */
	memset(&action, 0, sizeof(action));
	(void)sigemptyset(&action.sa_mask);
	for (number = 1; number < NSIG; number++) {
		action.sa_handler = SIG_DFL;
		if (number == SIGPIPE && ignore_pipe)
			action.sa_handler = SIG_IGN;

		/* The signal as sudo leaves it. */
		(void)sigaction(number, &action, NULL);
	}

	/* None is held. */
	(void)sigemptyset(&none);
	error = sigprocmask(SIG_SETMASK, &none, NULL);
	if (error != 0)
		return errno;

	/* Succeeded: the signals are sudo's own. */
	return 0;
}

/* Sets each limit, soft and hard, to the larger of the caller's and the least.  Returns 0 or errno. */
static int
process_set_limits(void)
{
	struct rlimit limit;
	rlim_t least;
	size_t index;
	int error;

	/* One that cannot be set refuses the whole run: a command must not run under a caller's low limit. */
	for (index = 0; index < sizeof(process_limits) / sizeof(process_limits[0]); index++) {
		limit = process_limits[index].value;
		least = process_limits[index].least;
		if (limit.rlim_cur < least)
			limit.rlim_cur = least;

		/* The hard limit at least the least. */
		if (limit.rlim_max < least)
			limit.rlim_max = least;

		/* Set, soft and hard. */
		error = setrlimit(process_limits[index].resource, &limit);
		if (error != 0)
			return errno;
	}

	/* Succeeded: the limits are set. */
	return 0;
}

/*
 * Notes the controlling terminal, the session and the parent.  All are 0 when
 * the kernel does not say, and terminal_error says why.
 */
static void
process_terminal(
	struct sudo_caller *caller)
{
	struct process_info info;
	pid_t pid;
	int descriptor;
	int asked;

	/* The kernel's list of processes. */
	descriptor = open("/dev/system", O_RDONLY | O_CLOEXEC);
	if (descriptor < 0) {
		caller->terminal_error = errno;
		return;
	}

	/* The first process after pid - 1, which is this one. */
	pid = getpid();
	memset(&info, 0, sizeof(info));
	info.pid = (int32_t)(pid - 1);
	asked = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS, &info);
	if (asked != 0)
		caller->terminal_error = errno;

	/* The list is closed once asked. */
	(void)close(descriptor);
	if (asked != 0)
		return;

	/* Only an answer of this layout, about this process. */
	if (info.version != KERN_SYSTEM_PROCESS_INFO_VERSION || info.struct_size != sizeof(info) || info.pid != (int32_t)pid) {
		caller->terminal_error = EIO;
		return;
	}

	/* The terminal (its device number), the session and the parent. */
	caller->terminal = info.has_controlling_terminal;
	caller->session = (pid_t)info.session;
	caller->parent = (pid_t)info.ppid;
}
