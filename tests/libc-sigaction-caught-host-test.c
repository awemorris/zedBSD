/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks which signals the C library notes in __libc_caught_signals (BUG-849).
 * A posix_spawn child puts every noted signal back to its default before it
 * execs, so a signal the program has since set to SIG_DFL or SIG_IGN must
 * not stay noted: the child would otherwise undo an ignore (the shell's
 * background command with SIGINT ignored, or `trap '' TERM; cmd`).  The
 * system call is a table here; src/libc/signal.c is built with its public
 * names changed, so that the host's own C library is left alone.
 *
 * Build and run from the top of the tree:
 *   names="abort kill psiginfo psignal raise sig2str sigaction sigaddset \
 *     sigaltstack sigdelset sigemptyset sigfillset sigismember signal \
 *     sigpending sigprocmask sigqueue sigsuspend sigtimedwait sigwait \
 *     sigwaitinfo str2sig strsignal"
 *   defs=; for n in $names; do defs="$defs -D$n=zed_$n"; done
 *   cc -std=gnu11 -O2 -Wall -Wextra -Werror -fno-builtin -nostdinc \
 *      -isystem include/libc -Iinclude -I. -Isrc/libc $defs \
 *      -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
 *      src/libc/signal.c tests/libc-sigaction-caught-host-test.c \
 *      -o build/tmp/libc-sigaction-caught-host-test
 *   build/tmp/libc-sigaction-caught-host-test
 */

#include <uapi/syscall.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern sigset_t __libc_caught_signals;
extern int __libc_sigaction_nocatch(int, const struct sigaction *, struct sigaction *);

/* The actions the stand-in kernel holds. */
static struct sigaction table[NSIG];

/* How many checks ran and how many failed. */
static int total;
static int failed;

static void handler_one(int signo);
static void check_int(long long got, long long expected, const char *what);
static void set_action(int signo, void (*handler)(int));
static void child_resets(void);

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

/* The one system call the library makes here: sigaction, kept in a table. */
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
	if (number != KERN_SYS_sigaction)
		return -1;
	action = (const struct sigaction *)b;
	old_action = (struct sigaction *)c;
	if (old_action != NULL)
		*old_action = table[a];
	if (action != NULL)
		table[a] = *action;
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

/* What a posix_spawn child does to the noted signals, on the stand-in table. */
static void
child_resets(void)
{
	struct sigaction action;
	int signo;

	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	for (signo = 1; signo <= SIGRTMAX; signo++) {
		if (sigismember(&__libc_caught_signals, signo) == 1)
			(void)__libc_sigaction_nocatch(signo, &action, NULL);
	}
}

/* Runs every check and reports the outcome as the last line. */
int
main(void)
{
	struct sigaction action;
	struct sigaction old_action;

	/* A handler is noted. */
	set_action(SIGINT, handler_one);
	check_int(sigismember(&__libc_caught_signals, SIGINT), 1, "handler is noted");

	/* Giving the signal back to the default leaves the set. */
	set_action(SIGINT, SIG_DFL);
	check_int(sigismember(&__libc_caught_signals, SIGINT), 0, "SIG_DFL leaves the set");

	/* Ignoring it leaves the set too, and the child then leaves the ignore as it is. */
	set_action(SIGTERM, handler_one);
	set_action(SIGTERM, SIG_IGN);
	check_int(sigismember(&__libc_caught_signals, SIGTERM), 0, "SIG_IGN leaves the set");
	child_resets();
	check_int((long long)(uintptr_t)table[SIGTERM].sa_handler,
		  (long long)(uintptr_t)SIG_IGN, "the child leaves an ignore");

	/* A handler still set is put back to the default by the child. */
	set_action(SIGUSR1, handler_one);
	child_resets();
	check_int((long long)(uintptr_t)table[SIGUSR1].sa_handler,
		  (long long)(uintptr_t)SIG_DFL, "the child resets a handler");

	/* The child's own sigaction does not change what the parent has noted. */
	set_action(SIGUSR2, handler_one);
	child_resets();
	check_int(sigismember(&__libc_caught_signals, SIGUSR2), 1, "the child leaves the set alone");

	/* Reading an action only changes nothing. */
	check_int(sigaction(SIGHUP, NULL, &old_action), 0, "read succeeds");
	check_int(sigismember(&__libc_caught_signals, SIGHUP), 0, "a read notes nothing");

	/* signal() goes the same way. */
	(void)signal(SIGQUIT, handler_one);
	check_int(sigismember(&__libc_caught_signals, SIGQUIT), 1, "signal handler is noted");
	(void)signal(SIGQUIT, SIG_IGN);
	check_int(sigismember(&__libc_caught_signals, SIGQUIT), 0, "signal SIG_IGN leaves the set");

	/* The old action given as the new one is still read before it is overwritten. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = handler_one;
	check_int(sigaction(SIGALRM, &action, &action), 0, "same structure succeeds");
	check_int(sigismember(&__libc_caught_signals, SIGALRM), 1, "same structure notes the new handler");

	printf("libc-sigaction-caught-host-test: %s (%d checks)\n", failed == 0 ? "PASS" : "FAIL", total);
	return failed == 0 ? 0 : 1;
}
