/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what a posix_spawn child does to __libc_caught_signals (BUG-849).
 * The child runs in its parent's memory until it execs, so whatever it
 * does to the set the library keeps is done to the parent's: it must put
 * the parent's handlers back to their default (the reset loop of
 * spawn_child, and POSIX_SPAWN_SETSIGDEF in spawn_child_setup) without
 * dropping them from the set, or a later spawn would let the handler run
 * in the child.
 *
 * It also checks that a dup2 file action from a descriptor to itself, which
 * dup2 leaves as it is, keeps that descriptor open over the exec.
 *
 * src/libc/posix.c is included whole, so that its static spawn_child and
 * spawn_child_setup are the ones run; every public name of posix.c and
 * signal.c is changed (zed_), the system call is a table, and exit and
 * execve return to the test.  Run it through
 * tests/libc-spawn-sigdefault-host-test.sh, which builds it.
 */

#include POSIX_C_PATH



extern int printf(const char *, ...);

/* The actions the stand-in kernel holds, and what the child did. */
static struct sigaction table[NSIG];
static sigset_t table_mask;
static void *resume[5];
static int execve_calls;

/* The file actions the child carried out: the dup2 calls, and the descriptors whose flags were cleared. */
static int dup2_calls;
static int cleared_calls;
static int cleared_descriptor;

/* How many checks ran and how many failed. */
static int total;
static int failed;

static void handler_one(int signo);
static void check_int(long long got, long long expected, const char *what);
static void set_action(int signo, void (*handler)(int));
static int run_child(const posix_spawnattr_t *attr, int error_expected);
static void check_dup2_action(int descriptor, int new_descriptor, int cleared);

/* The error number of the host is not the library's. */
static int library_errno;

int *
__libc_errno_location(void)
{
	return &library_errno;
}

void
__signal_restorer(void)
{
}

/* The system calls the child makes: sigaction in a table, the others returning. */
intptr_t
__syscall6(
	uint32_t number,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d,
	uintptr_t e,
	uintptr_t f)
{
	const struct sigaction *action;
	struct sigaction *old_action;

	(void)d;
	(void)e;
	(void)f;
	if (number == KERN_SYS_sigaction) {
		action = (const struct sigaction *)b;
		old_action = (struct sigaction *)c;
		if (old_action != NULL)
			*old_action = table[a];
		if (action != NULL)
			table[a] = *action;
		return 0;
	}
	if (number == KERN_SYS_sigprocmask) {
		table_mask = *(const sigset_t *)b;
		return 0;
	}
	if (number == KERN_SYS_dup2) {
		dup2_calls++;
		if (a == 9)
			return -EBADF;
		return (intptr_t)b;
	}
	if (number == KERN_SYS_fcntl) {
		if (b == F_SETFD && c == 0) {
			cleared_calls++;
			cleared_descriptor = (int)a;
		}
		return 0;
	}
	if (number == KERN_SYS_exit)
		__builtin_longjmp(resume, 1);
	if (number == KERN_SYS_execve) {
		execve_calls++;
		return -ENOENT;
	}
	return 0;
}

/* Does nothing: only its address is a handler. */
static void
handler_one(
	int signo)
{
	(void)signo;
}

/* Compares a value with what it should be and counts a failure. */
static void
check_int(
	long long got,
	long long expected,
	const char *what)
{
	total++;
	if (got != expected) {
		failed++;
		printf("FAIL %s: expected %lld got %lld\n", what, expected, got);
	}
}

/* Sets a signal's handler through sigaction. */
static void
set_action(
	int signo,
	void (*handler)(int))
{
	struct sigaction action;

	memset(&action, 0, sizeof(action));
	action.sa_handler = handler;
	check_int(sigaction(signo, &action, NULL), 0, "sigaction succeeds");
}

/* Runs spawn_child as the child of a posix_spawn would, to the point where it gives up its exec. */
static int
run_child(
	const posix_spawnattr_t *attr,
	int error_expected)
{
	struct spawn_request request;

	memset(&request, 0, sizeof(request));
	request.path = "/nonexistent/program";
	request.attr = attr;
	execve_calls = 0;
	if (__builtin_setjmp(resume) == 0)
		spawn_child(&request);
	check_int(execve_calls, error_expected, "the child reached exec");
	return request.error;
}

/* Carries out one dup2 file action, and checks whether the descriptor's flags are cleared. */
static void
check_dup2_action(
	int descriptor,
	int new_descriptor,
	int cleared)
{
	posix_spawn_file_actions_t actions;
	int error;

	/* The stand-in kernel has every descriptor but 9. */
	dup2_calls = 0;
	cleared_calls = 0;
	cleared_descriptor = -1;
	check_int(posix_spawn_file_actions_init(&actions), 0, "actions init");
	check_int(posix_spawn_file_actions_adddup2(&actions, descriptor, new_descriptor), 0, "adddup2");
	error = spawn_child_setup(&actions, NULL);
	check_int(error, descriptor == 9 ? EBADF : 0, "the dup2 action");
	check_int(dup2_calls, 1, "one dup2");
	check_int(cleared_calls, cleared, "the descriptors whose flags are cleared");
	check_int(cleared_descriptor, cleared ? new_descriptor : -1, "the descriptor whose flags are cleared");
	(void)posix_spawn_file_actions_destroy(&actions);
}

/* Runs every check and reports the outcome as the last line. */
int
main(void)
{
	posix_spawnattr_t attr;
	sigset_t defaults;
	int error;

	/* Handlers are noted. */
	set_action(SIGINT, handler_one);
	set_action(SIGHUP, handler_one);
	set_action(SIGUSR1, handler_one);
	set_action(SIGUSR2, handler_one);
	check_int(sigismember(&__libc_caught_signals, SIGINT), 1, "handler noted");

	/* A spawn with SIGUSR1 in SETSIGDEF: the child gives it the default, and the parent's set keeps it. */
	check_int(posix_spawnattr_init(&attr), 0, "attr init");
	sigemptyset(&defaults);
	sigaddset(&defaults, SIGUSR1);
	check_int(posix_spawnattr_setsigdefault(&attr, &defaults), 0, "attr sigdefault");
	check_int(posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF), 0, "attr flags");
	error = run_child(&attr, 1);
	check_int(error, ENOENT, "the exec error is left for the parent");
	check_int((long long)(uintptr_t)table[SIGUSR1].sa_handler,
		  (long long)(uintptr_t)SIG_DFL, "SETSIGDEF reset USR1");
	check_int(sigismember(&__libc_caught_signals, SIGUSR1), 1,
		  "SETSIGDEF leaves USR1 noted");

	/* The reset loop itself, for the signals not in SETSIGDEF, leaves the set alone too. */
	check_int((long long)(uintptr_t)table[SIGINT].sa_handler,
		  (long long)(uintptr_t)SIG_DFL, "the loop reset INT");
	check_int(sigismember(&__libc_caught_signals, SIGINT), 1, "the loop leaves INT noted");
	check_int(sigismember(&__libc_caught_signals, SIGHUP), 1, "the loop leaves HUP noted");
	check_int(sigismember(&__libc_caught_signals, SIGUSR2), 1, "the loop leaves USR2 noted");

	/* The parent sets the handlers again; a second spawn with every signal in SETSIGDEF (as libuv does) keeps the set. */
	set_action(SIGUSR1, handler_one);
	sigfillset(&defaults);
	check_int(posix_spawnattr_setsigdefault(&attr, &defaults), 0, "attr full sigdefault");
	error = run_child(&attr, 1);
	check_int((long long)(uintptr_t)table[SIGUSR1].sa_handler,
		  (long long)(uintptr_t)SIG_DFL, "a full SETSIGDEF reset USR1");
	check_int(sigismember(&__libc_caught_signals, SIGUSR1), 1,
		  "a full SETSIGDEF leaves USR1 noted");
	check_int(sigismember(&__libc_caught_signals, SIGINT), 1,
		  "a full SETSIGDEF leaves INT noted");
	check_int(sigismember(&__libc_caught_signals, SIGHUP), 1,
		  "a full SETSIGDEF leaves HUP noted");

	/* An ignore the program set is left as it is, by the loop and by SETSIGDEF of another signal. */
	set_action(SIGTERM, handler_one);
	set_action(SIGTERM, SIG_IGN);
	sigemptyset(&defaults);
	sigaddset(&defaults, SIGUSR2);
	check_int(posix_spawnattr_setsigdefault(&attr, &defaults), 0, "attr sigdefault 2");
	error = run_child(&attr, 1);
	check_int((long long)(uintptr_t)table[SIGTERM].sa_handler,
		  (long long)(uintptr_t)SIG_IGN, "the child leaves an ignore");

	/* SETSIGDEF gives a signal the default that is ignored, which the reset loop does not touch. */
	sigemptyset(&defaults);
	sigaddset(&defaults, SIGTERM);
	check_int(posix_spawnattr_setsigdefault(&attr, &defaults), 0, "attr sigdefault 3");
	error = run_child(&attr, 1);
	check_int((long long)(uintptr_t)table[SIGTERM].sa_handler,
		  (long long)(uintptr_t)SIG_DFL, "SETSIGDEF resets an ignore");
	(void)error;

	/* A descriptor duplicated onto itself loses FD_CLOEXEC; one that is not open is an error. */
	check_dup2_action(5, 6, 0);
	check_dup2_action(5, 5, 1);
	check_dup2_action(9, 9, 0);

	printf("libc-spawn-sigdefault-host-test: %s (%d checks)\n", failed == 0 ? "PASS" : "FAIL", total);
	return failed == 0 ? 0 : 1;
}
