/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests signal(3) and siginterrupt(3) from src/libc/signal.c and
 * src/libc/xsi-process.c against a stand-in kernel sigaction syscall table.
 *
 * Built by tests/libc-signal-restart-host-test.sh with the library's public
 * names prefixed with zed_ so the host C library is left untouched.
 */

#include <uapi/syscall.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern sighandler_t zed_signal(int sig, sighandler_t handler);
extern int zed_siginterrupt(int sig, int flag);
extern int zed_sigaction(int sig, const struct sigaction *act, struct sigaction *oldact);
extern int zed_sigemptyset(sigset_t *set);

/* Stand-in kernel signal action table. */
static struct sigaction kernel_table[NSIG];

/* Captures the last KERN_SYS_sigaction invocation that installed an action. */
static int last_set_signo;
static struct sigaction last_set_action;
static int set_call_count;

/* When non-zero, causes the next matching KERN_SYS_sigaction to fail with this errno. */
static int inject_fail_on_set;
static int inject_fail_errno;

/* Library errno storage (separate from host errno). */
static int library_errno;

/* Test counters. */
static int total_checks;
static int failed_checks;

static void handler_a(int signo);
static void handler_b(int signo);
static void reset_kernel_table(void);
static void check_eq(long long got, long long expected, const char *label);
static void check_ptr(sighandler_t got, sighandler_t expected, const char *label);

int *
__libc_errno_location(void)
{
	return &library_errno;
}

void
__signal_restorer(void)
{
}

/* Stand-in kernel syscall entry handling KERN_SYS_sigaction. */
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
	int signo;
	const struct sigaction *action;
	struct sigaction *old_action;

	(void)d;
	(void)e;
	(void)f;
	if (number != KERN_SYS_sigaction)
		return -ENOSYS;
	signo = (int)a;
	action = (const struct sigaction *)b;
	old_action = (struct sigaction *)c;
	if (signo < 1 || signo >= NSIG)
		return -EINVAL;
	if (action != NULL && (signo == SIGKILL || signo == SIGSTOP))
		return -EINVAL;
	if (action != NULL && inject_fail_on_set != 0) {
		int err = inject_fail_errno;
		inject_fail_on_set = 0;
		return -err;
	}
	if (old_action != NULL)
		*old_action = kernel_table[signo];
	if (action != NULL) {
		kernel_table[signo] = *action;
		last_set_signo = signo;
		last_set_action = *action;
		set_call_count++;
	}
	return 0;
}

/* Dummy handler A. */
static void
handler_a(
	int signo)
{
	(void)signo;
}

/* Dummy handler B. */
static void
handler_b(
	int signo)
{
	(void)signo;
}

/* Clears the stand-in kernel table and syscall capture state. */
static void
reset_kernel_table(
	void)
{
	memset(kernel_table, 0, sizeof(kernel_table));
	memset(&last_set_action, 0, sizeof(last_set_action));
	last_set_signo = 0;
	set_call_count = 0;
	inject_fail_on_set = 0;
	inject_fail_errno = 0;
	library_errno = 0;
}

/* Compares two integer values and records a failure on mismatch. */
static void
check_eq(
	long long got,
	long long expected,
	const char *label)
{
	total_checks++;
	if (got != expected) {
		failed_checks++;
		printf("FAIL %s: expected %lld got %lld\n", label, expected, got);
	}
}

/* Compares two signal handler pointers and records a failure on mismatch. */
static void
check_ptr(
	sighandler_t got,
	sighandler_t expected,
	const char *label)
{
	total_checks++;
	if (got != expected) {
		failed_checks++;
		printf("FAIL %s: handler pointer mismatch\n", label);
	}
}

/*
 * Runs all signal(3) and siginterrupt(3) unit checks.
 */
int
main(
	void)
{
	sighandler_t previous;
	struct sigaction custom;
	int status;

	/* Basic signal(): sets SA_RESTART, empty sa_mask, returns previous handler. */
	reset_kernel_table();
	previous = zed_signal(SIGINT, handler_a);
	check_ptr(previous, SIG_DFL, "signal initial return SIG_DFL");
	check_eq(last_set_signo, SIGINT, "signal signo");
	check_eq(last_set_action.sa_flags, SA_RESTART, "signal sets SA_RESTART");
	check_eq((long long)last_set_action.sa_mask, 0, "signal empty sa_mask");
	check_ptr(last_set_action.sa_handler, handler_a, "signal installs handler_a");

	previous = zed_signal(SIGINT, handler_b);
	check_ptr(previous, handler_a, "signal returns previous handler_a");
	check_eq(last_set_action.sa_flags, SA_RESTART, "second signal keeps SA_RESTART");

	/* Invalid signal numbers and uncatchable signals return SIG_ERR and set errno. */
	library_errno = 0;
	previous = zed_signal(0, handler_a);
	check_ptr(previous, SIG_ERR, "signal(0) returns SIG_ERR");
	check_eq(library_errno, EINVAL, "signal(0) sets EINVAL");

	library_errno = 0;
	previous = zed_signal(SIGKILL, handler_a);
	check_ptr(previous, SIG_ERR, "signal(SIGKILL) returns SIG_ERR");
	check_eq(library_errno, EINVAL, "signal(SIGKILL) sets EINVAL");

	/* Case 1: siginterrupt(sig, 1) -> subsequent signal() does NOT set SA_RESTART. */
	reset_kernel_table();
	status = zed_siginterrupt(SIGINT, 1);
	check_eq(status, 0, "case1 siginterrupt(SIGINT, 1) succeeds");
	check_eq(kernel_table[SIGINT].sa_flags & SA_RESTART, 0,
		 "case1 siginterrupt clears SA_RESTART");
	previous = zed_signal(SIGINT, handler_a);
	check_ptr(previous, SIG_DFL, "case1 signal returns SIG_DFL");
	check_eq(last_set_action.sa_flags & SA_RESTART, 0,
		 "case1 signal after siginterrupt(1) omits SA_RESTART");

	/* Case 3: siginterrupt on SIGINT does not affect other signal numbers (SIGTERM). */
	previous = zed_signal(SIGTERM, handler_b);
	check_ptr(previous, SIG_DFL, "case3 signal(SIGTERM) returns SIG_DFL");
	check_eq(last_set_action.sa_flags & SA_RESTART, SA_RESTART,
		 "case3 SIGTERM still gets SA_RESTART");

	/* Case 2: siginterrupt(sig, 0) -> subsequent signal() DOES set SA_RESTART again. */
	status = zed_siginterrupt(SIGINT, 0);
	check_eq(status, 0, "case2 siginterrupt(SIGINT, 0) succeeds");
	check_eq(kernel_table[SIGINT].sa_flags & SA_RESTART, SA_RESTART,
		 "case2 siginterrupt sets SA_RESTART");
	previous = zed_signal(SIGINT, handler_b);
	check_ptr(previous, handler_a, "case2 signal returns handler_a");
	check_eq(last_set_action.sa_flags & SA_RESTART, SA_RESTART,
		 "case2 signal after siginterrupt(0) sets SA_RESTART");

	/* Case 4a: failed siginterrupt (invalid signo) does not alter the mask. */
	library_errno = 0;
	status = zed_siginterrupt(0, 1);
	check_eq(status, -1, "case4a siginterrupt(0, 1) fails");
	check_eq(library_errno, EINVAL, "case4a siginterrupt(0, 1) sets EINVAL");

	library_errno = 0;
	status = zed_siginterrupt(SIGKILL, 1);
	check_eq(status, -1, "case4a siginterrupt(SIGKILL, 1) fails");
	check_eq(library_errno, EINVAL, "case4a siginterrupt(SIGKILL, 1) sets EINVAL");

	/* Case 4b: failed sigaction inside siginterrupt(SIGUSR1, 1) does not set mask bit. */
	inject_fail_on_set = 1;
	inject_fail_errno = EIO;
	library_errno = 0;
	status = zed_siginterrupt(SIGUSR1, 1);
	check_eq(status, -1, "case4b siginterrupt fails when sigaction fails");
	check_eq(library_errno, EIO, "case4b siginterrupt preserves errno");
	previous = zed_signal(SIGUSR1, handler_a);
	check_ptr(previous, SIG_DFL, "case4b signal(SIGUSR1) succeeds");
	check_eq(last_set_action.sa_flags & SA_RESTART, SA_RESTART,
		 "case4b failed siginterrupt(1) did not disable SA_RESTART");

	/* Also verify failed siginterrupt(sig, 0) does not clear an already-set bit. */
	status = zed_siginterrupt(SIGUSR2, 1);
	check_eq(status, 0, "case4c siginterrupt(SIGUSR2, 1) succeeds");
	inject_fail_on_set = 1;
	inject_fail_errno = EIO;
	library_errno = 0;
	status = zed_siginterrupt(SIGUSR2, 0);
	check_eq(status, -1, "case4c failed siginterrupt(SIGUSR2, 0) returns -1");
	check_eq(library_errno, EIO, "case4c preserves errno");
	previous = zed_signal(SIGUSR2, handler_a);
	check_ptr(previous, SIG_DFL, "case4c signal(SIGUSR2) succeeds");
	check_eq(last_set_action.sa_flags & SA_RESTART, 0,
		 "case4c failed siginterrupt(0) kept SA_RESTART disabled");

	/* Case 5: signal() -> siginterrupt(sig, 1) order clears SA_RESTART on active action. */
	reset_kernel_table();
	previous = zed_signal(SIGHUP, handler_a);
	check_ptr(previous, SIG_DFL, "case5 signal(SIGHUP) returns SIG_DFL");
	check_eq(kernel_table[SIGHUP].sa_flags & SA_RESTART, SA_RESTART,
		 "case5 initial signal sets SA_RESTART");
	status = zed_siginterrupt(SIGHUP, 1);
	check_eq(status, 0, "case5 siginterrupt(SIGHUP, 1) succeeds");
	check_eq(kernel_table[SIGHUP].sa_flags & SA_RESTART, 0,
		 "case5 siginterrupt clears SA_RESTART on installed action");
	check_ptr(kernel_table[SIGHUP].sa_handler, handler_a,
		  "case5 siginterrupt preserves handler_a");

	/* Case 6: sigaction() (with or without SA_RESTART) is unaffected by and does not alter the mask. */
	memset(&custom, 0, sizeof(custom));
	custom.sa_handler = handler_b;
	(void)zed_sigemptyset(&custom.sa_mask);
	custom.sa_flags = SA_RESTART;
	status = zed_sigaction(SIGHUP, &custom, NULL);
	check_eq(status, 0, "case6 sigaction(SIGHUP, SA_RESTART) succeeds");
	check_eq(kernel_table[SIGHUP].sa_flags & SA_RESTART, SA_RESTART,
		 "case6 sigaction keeps SA_RESTART despite siginterrupt(SIGHUP, 1)");
	previous = zed_signal(SIGHUP, handler_a);
	check_ptr(previous, handler_b, "case6 signal(SIGHUP) returns handler_b");
	check_eq(last_set_action.sa_flags & SA_RESTART, 0,
		 "case6 sigaction(SA_RESTART) did not clear siginterrupt mask");

	memset(&custom, 0, sizeof(custom));
	custom.sa_handler = handler_b;
	(void)zed_sigemptyset(&custom.sa_mask);
	custom.sa_flags = 0;
	status = zed_sigaction(SIGTERM, &custom, NULL);
	check_eq(status, 0, "case6 sigaction(SIGTERM, 0) succeeds");
	check_eq(kernel_table[SIGTERM].sa_flags & SA_RESTART, 0,
		 "case6 sigaction keeps sa_flags=0");
	previous = zed_signal(SIGTERM, handler_a);
	check_ptr(previous, handler_b, "case6 signal(SIGTERM) returns handler_b");
	check_eq(last_set_action.sa_flags & SA_RESTART, SA_RESTART,
		 "case6 sigaction(0) did not set siginterrupt mask");

	if (failed_checks != 0) {
		printf("libc-signal-restart-host-test: %d/%d checks failed\n",
		       failed_checks, total_checks);
		return 1;
	}
	printf("libc-signal-restart-host-test: %d/%d checks passed\n",
	       total_checks, total_checks);
	return 0;
}
