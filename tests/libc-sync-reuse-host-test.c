/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that a waiter of a condition is not held by the next user of the
 * condition's memory.
 *
 * A waiter remembers the word of the condition, frees its mutex and only then
 * asks the kernel to compare the word and sleep.  In that gap the condition may
 * be broadcast, destroyed and made anew at the same address, and waited on
 * again.  The word must then differ from the one the first waiter remembers.
 *
 * The functions are cut out of the C library by the shell script beside this
 * file and included here.  No thread is started: what the other threads do in
 * the gap is done inside the stand-in for the kernel's wait.
 */

#include <uapi/usync.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The library's name for its mark. */
#define COND_WAITERS		0x80000000U

/* The system call the included functions make. */
#define KERN_SYS_usync		1

/*
 * The library's objects, whose members have the library's names.
 */
struct zed_mutex {
	volatile uint32_t locked;
};
struct zed_cond {
	volatile uint32_t sequence;
	unsigned pshared;
	unsigned clock;
};
struct zed_condattr {
	unsigned clock;
	unsigned pshared;
};

/* What the C library calls on its way through the included functions. */
static intptr_t test_syscall(uintptr_t address, uintptr_t operation, uintptr_t value, uintptr_t timeout, uintptr_t count, uintptr_t flags);
static intptr_t syscall_result(intptr_t result);
static void test_testcancel(void);
static int test_unlock(struct zed_mutex *m);
static int test_relock(struct zed_mutex *m);
static int __pthread_cancel_enabled(void);
static int cancel_pending(void);
static int usync_wait_word_flags_cancelable(volatile uint32_t *address, uint32_t value, const struct timespec *timeout, int pshared, int cancelable, unsigned timeout_flags);
static intptr_t call(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f);
#ifdef HAVE_TICKETS
static uint32_t cond_ticket(void);
#endif
int zed_cond_init(struct zed_cond *c, const struct zed_condattr *a);
int zed_cond_destroy(struct zed_cond *c);
int zed_cond_signal(struct zed_cond *c);
int zed_cond_broadcast(struct zed_cond *c);

/* The host's C library has names and types of its own for these. */
#define pthread_mutex_t			struct zed_mutex
#define pthread_cond_t			struct zed_cond
#define pthread_condattr_t		struct zed_condattr
#define pthread_mutex_unlock		test_unlock
#define pthread_mutex_lock		test_relock
#define pthread_cond_init		zed_cond_init
#define pthread_cond_destroy		zed_cond_destroy
#define pthread_cond_signal		zed_cond_signal
#define pthread_cond_broadcast		zed_cond_broadcast
#define pthread_testcancel		test_testcancel
#define __syscall6(number, a, b, c, d, e, f)	((void)(number), test_syscall(a, b, c, d, e, f))
#include SECTION_INC
#undef pthread_mutex_t
#undef pthread_cond_t
#undef pthread_condattr_t

/* The name of the running case, and how many of its checks have failed. */
static const char *case_name;
static int failures;

/* The condition and the mutex of the case. */
static struct zed_cond cond;
static struct zed_mutex mutex;

/* What the next wait does before it returns; taken once. */
static void (*wait_hook)(void);

/* The value the latest wait was given: what that waiter remembers. */
static uint32_t wait_value;

/* How many waits and wakes the kernel has been asked for, and the last wake. */
static int waits;
static int wakes;
static uintptr_t wake_count;
static uintptr_t wake_flags;

/* The value the first waiter of a case remembers. */
static uint32_t first_value;

/* How many of the sixteen runs of the signal case the word has matched. */
static int matches;

/* The signals of the running run of that case, before and after the reuse. */
static int signals_before;
static int signals_after;

/* Records a failed check of the running case. */
static void
check(
	int ok,
	const char *what)
{
	if (!ok) {
		printf("FAIL: %s: %s\n", case_name, what);
		failures++;
	}
}

/* Stands for the kernel: a wait returns as woken, a wake is recorded. */
static intptr_t
test_syscall(
	uintptr_t address,
	uintptr_t operation,
	uintptr_t value,
	uintptr_t timeout,
	uintptr_t count,
	uintptr_t flags)
{
	void (*hook)(void);

	(void)address;
	(void)timeout;
	if (operation == KERN_USYNC_WAIT) {
		waits++;
		wait_value = (uint32_t)value;
		hook = wait_hook;
		wait_hook = NULL;
		if (hook != NULL)
			hook();
		return 0;
	}

	wakes++;
	wake_count = count;
	wake_flags = flags;
	return 0;
}

/* Takes the error number out of a system call's answer. */
static intptr_t
syscall_result(
	intptr_t result)
{
	if (result < 0) {
		errno = (int)-result;
		return -1;
	}

	return result;
}

/* No case here cancels a thread. */
static void
test_testcancel(
	void)
{
}

/* Frees the mutex for a wait. */
static int
test_unlock(
	struct zed_mutex *m)
{
	m->locked = 0U;
	return 0;
}

/* Takes the mutex again after a wait. */
static int
test_relock(
	struct zed_mutex *m)
{
	m->locked = 1U;
	return 0;
}

/* No wait can be cancelled. */
static int
__pthread_cancel_enabled(
	void)
{
	return 0;
}

/* Nor is there a request. */
static int
cancel_pending(
	void)
{
	return 0;
}

/* Sets the counter of the tickets, as another process has its own. */
static void
tickets_restart(
	void)
{
#ifdef HAVE_TICKETS
	cond_tickets.last = 0U;
#endif
}

/* Makes the case's condition, of one process or of several. */
static void
make_cond(
	unsigned pshared)
{
	struct zed_condattr attr;
	int error;

	attr.clock = CLOCK_REALTIME;
	attr.pshared = pshared;
	error = zed_cond_init(&cond, &attr);
	check(error == 0, "the condition is made");
}

/* Waits on the case's condition once; the hook runs inside the kernel's wait. */
static void
wait_once(
	void (*hook)(void))
{
	int error;

	wait_hook = hook;
	mutex.locked = 1U;
	error = cond_wait(&cond, &mutex, NULL, CLOCK_REALTIME);
	check(error == 0, "a wait that was woken");
}

/* Signals the case's condition a number of times. */
static void
signal_times(
	int times)
{
	int error;
	int i;

	for (i = 0; i < times; i++) {
		error = zed_cond_signal(&cond);
		check(error == 0, "a signal");
	}
}

/* Broadcasts, destroys and makes the condition anew. */
static void
end_and_init(
	void)
{
	unsigned pshared;
	int error;

	pshared = cond.pshared;
	error = zed_cond_broadcast(&cond);
	check(error == 0, "a broadcast");
	error = zed_cond_destroy(&cond);
	check(error == 0, "a destroy");
	make_cond(pshared);
}

/* In the first waiter's gap: reuse by destroy and init, and a second waiter. */
static void
hook_reuse_init(
	void)
{
	first_value = wait_value;
	end_and_init();
	wait_once(NULL);
	check(cond.sequence != first_value, "the word differs from the remembered one");
}

/* The same, where the new condition is written by its initializer. */
static void
hook_reuse_static(
	void)
{
	static const struct zed_cond initial = { 0U, 0U, CLOCK_REALTIME };
	int error;

	first_value = wait_value;
	error = zed_cond_broadcast(&cond);
	check(error == 0, "a broadcast");
	cond = initial;
	wait_once(NULL);
	check(cond.sequence != first_value, "the word differs from the remembered one");
}

/* In the second waiter's wait: some signals, then the first waiter compares. */
static void
hook_signals_after(
	void)
{
	signal_times(signals_after);
	if (cond.sequence == first_value)
		matches++;
}

/* In the first waiter's gap, with a mark already there: reuse and signals. */
static void
hook_reuse_signals(
	void)
{
	first_value = wait_value;
	end_and_init();
	wait_once(hook_signals_after);
}

/* Reuse by destroy and init. */
static void
case_reuse_init(
	void)
{
	make_cond(0U);
	wait_once(hook_reuse_init);
}

/* Reuse by a static initializer. */
static void
case_reuse_static(
	void)
{
	make_cond(0U);
	wait_once(hook_reuse_static);
}

/* Up to three signals before the reuse and up to three after it. */
static void
case_reuse_signals(
	void)
{
	for (signals_before = 0; signals_before <= 3; signals_before++) {
		for (signals_after = 0; signals_after <= 3; signals_after++) {
			make_cond(0U);

			/* A first waiter leaves the mark, without which a signal does nothing. */
			wait_once(NULL);
			signal_times(signals_before);
			wait_once(hook_reuse_signals);
		}
	}
	check(matches == 0, "the word never matches the remembered one");
}

/* In a wait of a condition that is kept: what a signal and a broadcast do. */
static void
hook_kept(
	void)
{
	uint32_t before;
	uintptr_t flags;
	int error;

	flags = cond.pshared != 0U ? 0U : KERN_USYNC_PRIVATE;
	before = cond.sequence;
	wakes = 0;
	error = zed_cond_signal(&cond);
	check(error == 0, "a signal");
	check(cond.sequence != before, "a signal moves the word");
	check((cond.sequence & COND_WAITERS) != 0U, "a signal keeps the mark");
	check(wakes == 1 && wake_count == 1U, "a signal wakes one");
	check(wake_flags == flags, "whether the wake is private");

	before = cond.sequence;
	wakes = 0;
	error = zed_cond_broadcast(&cond);
	check(error == 0, "a broadcast");
	check((cond.sequence & COND_WAITERS) == 0U, "a broadcast clears the mark");
	check(wakes == 1 && wake_count == UINT32_MAX, "a broadcast wakes all");
	check(wake_flags == flags, "whether the wake is private");
}

/* A signal and a broadcast on a condition that is kept. */
static void
case_kept(
	void)
{
	make_cond(0U);
	wait_once(hook_kept);
	make_cond(1U);
	wait_once(hook_kept);
}

/* With nobody waiting, a signal and a broadcast do nothing. */
static void
case_nobody(
	void)
{
	unsigned pshared;
	int error;

	for (pshared = 0U; pshared <= 1U; pshared++) {
		make_cond(pshared);
		error = zed_cond_signal(&cond);
		check(error == 0, "a signal");
		error = zed_cond_broadcast(&cond);
		check(error == 0, "a broadcast");
		check(cond.sequence == 0U, "the word is left alone");
	}
	check(waits == 0 && wakes == 0, "the kernel is not asked");
}

/* In the first waiter's wait: a second waiter remembers the same word. */
static void
hook_two(
	void)
{
	uint32_t before;

	first_value = wait_value;
	before = cond.sequence;
	wait_once(NULL);
	check(wait_value == first_value, "both remember the same value");
	check(cond.sequence == before, "the second does not move the word");
}

/* Two waiters. */
static void
case_two_waiters(
	void)
{
	make_cond(0U);
	wait_once(hook_two);
}

/* In a shared condition's wait: a signal from a process with the same count. */
static void
hook_shared_signal(
	void)
{
	first_value = wait_value;
	tickets_restart();
	signal_times(1);
	check(cond.sequence != first_value, "the word differs from the remembered one");
}

/* A signal of a shared condition by another process. */
static void
case_shared_signal(
	void)
{
	make_cond(1U);
	tickets_restart();
	wait_once(hook_shared_signal);
}

/* In a shared condition's wait: a broadcast and a new waiter of another process. */
static void
hook_shared_broadcast(
	void)
{
	int error;

	first_value = wait_value;
	tickets_restart();
	error = zed_cond_broadcast(&cond);
	check(error == 0, "a broadcast");
	wait_once(NULL);
	check(cond.sequence != first_value, "the word differs from the remembered one");
}

/* A broadcast of a shared condition by another process. */
static void
case_shared_broadcast(
	void)
{
	make_cond(1U);
	tickets_restart();
	wait_once(hook_shared_broadcast);
}

/* Runs a case in a process of its own; reports whether it passed. */
static int
run_case(
	const char *name,
	void (*body)(void))
{
	pid_t child;
	int status;

	fflush(stdout);
	child = fork();
	if (child < 0) {
		printf("FAIL: cannot start a process\n");
		return 0;
	}
	if (child == 0) {
		case_name = name;
		body();
		fflush(stdout);
		_exit(failures != 0);
	}

	/* A case that crashes fails as one that does not pass its checks. */
	(void)waitpid(child, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: %s\n", name);
		return 0;
	}

	/* Succeeded: every check of the case held. */
	return 1;
}

int
main(
	void)
{
	static const struct {
		const char *name;
		void (*body)(void);
	} cases[] = {
		{ "1 a condition made anew by destroy and init", case_reuse_init },
		{ "2 a condition made anew by its initializer", case_reuse_static },
		{ "3 signals before and after the reuse", case_reuse_signals },
		{ "4 signal and broadcast of a kept condition", case_kept },
		{ "5 signal and broadcast with nobody waiting", case_nobody },
		{ "6 two waiters", case_two_waiters },
		{ "7 a signal of a shared condition", case_shared_signal },
		{ "8 a broadcast of a shared condition", case_shared_broadcast },
	};
	size_t i;
	int passed;
	int failed;

	/* Runs every case, whatever became of the ones before. */
	failed = 0;
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		passed = run_case(cases[i].name, cases[i].body);
		if (!passed)
			failed++;
	}

	/* The line to read. */
	printf("libc-sync-reuse-host-test: %s, %d of %d cases\n", failed == 0 ? "PASS" : "FAIL", (int)i - failed, (int)i);
	return failed != 0;
}
