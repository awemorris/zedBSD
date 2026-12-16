/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the i386 atomic-operation guard.
 *
 * It includes src/hal/i386/atomic.c with I386_ATOMIC_GUARD_TEST set, as a
 * 32-bit program, so that the guard's LOCK CMPXCHG runs for real.  Each
 * thread stands for a CPU and names its CPU by a thread-local token; a
 * signal handler stands for an NMI that enters the region of the CPU it
 * interrupts.  The instructions that need ring 0 (the interrupt mask and the
 * descriptor table register) are not run: the test calls the guard's own
 * functions.  One case per process:
 *
 *   i386-atomic-guard-host-test T1 .. T9
 *
 * tests/i386-atomic-guard-host-test.sh builds it, runs every case in a
 * process of its own under timeout, runs the mutation check and the static
 * checks.  The cases:
 *
 *   T1  a free guard is taken and released; the word holds the token
 *   T2  the CPU that holds the guard takes it again without waiting
 *   T3  another CPU holds the guard: the waiter keeps waiting, and takes it
 *       after the holder releases it
 *   T4  a release by a CPU that does not hold the guard changes nothing
 *   T5  abandon frees the guard of its own CPU only, and runs no LOCK
 *       CMPXCHG before a second CPU starts
 *   T6  the cookie of a nested entry holds no guard, and its leave keeps the
 *       outer region's guard
 *   T7  a leave by a CPU that does not hold the guard traps
 *   T8  four CPUs and signal handlers that nest in each other
 *   T9  a handler that finds its own region is interrupted by a second
 *       handler before it does anything
 */

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../src/hal/i386/atomic.c"

#define CPUS		4
#define ROUNDS		300000U
#define TOKEN_A		0x1000U
#define TOKEN_B		0x2000U

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			exit(1);					\
		}							\
	} while (0)

volatile unsigned i386_smp_started = 1;

/* The calling thread's CPU token; zero is never used. */
static __thread unsigned test_token;

unsigned
i386_atomic_guard_test_token(void)
{
	return test_token;
}

/* What the workers and the handlers share. */
static volatile unsigned shared;
static volatile unsigned handled;
static volatile unsigned nested;
static volatile unsigned first_hits;
static volatile unsigned second_in_first;
static volatile int signals_done;
static volatile int stop_workers;
static unsigned worker_rounds[CPUS];
static pthread_t workers[CPUS];
static __thread volatile int in_first;
static int own_region_first;

/* Delays a little between the read and the write of a non-atomic update. */
static void
pause_short(void)
{
	volatile int index;

	for (index = 0; index < 3; index++)
		;
}

/* Adds one to the shared word with a gap between the read and the write. */
static void
shared_increment(void)
{
	unsigned value;

	value = shared;
	pause_short();
	shared = value + 1U;
}

/* T1 */
static void
test_take_release(void)
{
	atomic_guard = 0U;
	CHECK(atomic_guard_take(TOKEN_A) == 0U);
	CHECK(atomic_guard == TOKEN_A);
	CHECK(atomic_guard_release(TOKEN_A) == TOKEN_A);
	CHECK(atomic_guard == 0U);
}

/* T2 */
static void
test_take_again(void)
{
	atomic_guard = TOKEN_A;
	CHECK(atomic_guard_take(TOKEN_A) == 1U);
	CHECK(atomic_guard == TOKEN_A);
}

static volatile int waiter_done;
static volatile unsigned waiter_result;

static void *
waiter_main(void *argument)
{
	(void)argument;
	test_token = TOKEN_B;
	waiter_result = atomic_guard_take(TOKEN_B);
	waiter_done = 1;
	return NULL;
}

/* T3 */
static void
test_wait(void)
{
	pthread_t thread;

	atomic_guard = 0U;
	CHECK(atomic_guard_take(TOKEN_A) == 0U);
	CHECK(pthread_create(&thread, NULL, waiter_main, NULL) == 0);
	usleep(100000);
	CHECK(waiter_done == 0);
	CHECK(atomic_guard == TOKEN_A);
	CHECK(atomic_guard_release(TOKEN_A) == TOKEN_A);
	CHECK(pthread_join(thread, NULL) == 0);
	CHECK(waiter_done == 1 && waiter_result == 0U);
	CHECK(atomic_guard == TOKEN_B);
	CHECK(atomic_guard_release(TOKEN_B) == TOKEN_B);
	CHECK(atomic_guard == 0U);
}

/* T4 */
static void
test_release_other(void)
{
	atomic_guard = TOKEN_A;
	CHECK(atomic_guard_release(TOKEN_B) == TOKEN_A);
	CHECK(atomic_guard == TOKEN_A);
	atomic_guard = 0U;
	CHECK(atomic_guard_release(TOKEN_A) == 0U);
	CHECK(atomic_guard == 0U);
}

/* T5 */
static void
test_abandon(void)
{
	test_token = TOKEN_A;

	/* Another CPU's guard stays. */
	atomic_guard = TOKEN_B;
	i386_atomic_guard_abandon();
	CHECK(atomic_guard == TOKEN_B);

	/* Its own guard is given up, and the next CPU takes it without waiting. */
	atomic_guard = TOKEN_A;
	i386_atomic_guard_abandon();
	CHECK(atomic_guard == 0U);
	CHECK(atomic_guard_take(TOKEN_B) == 0U);
	CHECK(atomic_guard == TOKEN_B);

	/* Before a second CPU starts nothing is touched. */
	i386_smp_started = 0;
	atomic_guard = TOKEN_A;
	i386_atomic_guard_abandon();
	CHECK(atomic_guard == TOKEN_A);
	i386_smp_started = 1;

	/* A free guard stays free. */
	atomic_guard = 0U;
	i386_atomic_guard_abandon();
	CHECK(atomic_guard == 0U);
}

/* T6 */
static void
test_nested_cookie(void)
{
	uintptr_t outer;
	uintptr_t inner;
	uintptr_t other;

	test_token = TOKEN_A;
	atomic_guard = 0U;
	outer = atomic_guard_enter(0U, TOKEN_A);
	CHECK(outer == ATOMIC_COOKIE_GUARD);
	CHECK(atomic_guard == TOKEN_A);

	/* An entry that finds its own token holds nothing. */
	inner = atomic_guard_enter(0U, TOKEN_A);
	CHECK(inner == 0U);
	hal_atomic_leave(inner);
	CHECK(atomic_guard == TOKEN_A);

	hal_atomic_leave(outer);
	CHECK(atomic_guard == 0U);

	/* An entry with the interrupt bit set keeps it and takes the guard. */
	other = atomic_guard_enter(ATOMIC_COOKIE_IF, TOKEN_B);
	CHECK(other == (ATOMIC_COOKIE_IF | ATOMIC_COOKIE_GUARD));
	CHECK(atomic_guard_release(TOKEN_B) == TOKEN_B);
}

/* T7: runs one leave in a child process; returns the signal that ended it, or 0. */
static int
leave_in_child(unsigned word)
{
	pid_t child;
	int status;
	struct rlimit limit;

	fflush(NULL);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		limit.rlim_cur = 0;
		limit.rlim_max = 0;
		(void)setrlimit(RLIMIT_CORE, &limit);
		test_token = TOKEN_A;
		atomic_guard = word;
		hal_atomic_leave(ATOMIC_COOKIE_GUARD);
		_exit(0);
	}
	CHECK(waitpid(child, &status, 0) == child);
	if (WIFSIGNALED(status))
		return WTERMSIG(status);
	return 0;
}

static void
test_leave_trap(void)
{
	int signal_number;

	signal_number = leave_in_child(TOKEN_B);
	CHECK(signal_number == SIGILL || signal_number == SIGTRAP);
	signal_number = leave_in_child(0U);
	CHECK(signal_number == SIGILL || signal_number == SIGTRAP);
	signal_number = leave_in_child(TOKEN_A);
	CHECK(signal_number == 0);
}

/* The work an NMI handler does in a region: nested ones touch nothing the region touches.  Returns 1 when it was nested. */
static int
handler_operation(void)
{
	uintptr_t cookie;
	int was_nested;

	was_nested = 0;
	cookie = atomic_guard_enter(0U, test_token);
	if ((cookie & ATOMIC_COOKIE_GUARD) != 0U) {
		shared_increment();
		__atomic_fetch_add(&handled, 1U, __ATOMIC_SEQ_CST);
	} else {
		__atomic_fetch_add(&nested, 1U, __ATOMIC_SEQ_CST);
		was_nested = 1;
	}
	hal_atomic_leave(cookie);
	return was_nested;
}

static void
handler_second(int number)
{
	(void)number;
	if (handler_operation() != 0 && in_first)
		__atomic_fetch_add(&second_in_first, 1U, __ATOMIC_SEQ_CST);
}

static void
handler_first(int number)
{
	volatile int index;

	(void)number;
	in_first = 1;

	/* The dispatcher's order: a second entry comes before the first one does anything. */
	if (own_region_first && atomic_guard == test_token) {
		__atomic_fetch_add(&first_hits, 1U, __ATOMIC_SEQ_CST);
		pthread_kill(pthread_self(), SIGUSR2);
	}
	for (index = 0; index < 200; index++)
		;
	handler_operation();
	in_first = 0;
}

static void *
worker_main(void *argument)
{
	unsigned index;
	uintptr_t cookie;

	test_token = ((unsigned)(uintptr_t)argument + 1U) * TOKEN_A;
	for (index = 0; index < ROUNDS && !stop_workers; index++) {
		cookie = atomic_guard_enter(0U, test_token);
		CHECK((cookie & ATOMIC_COOKIE_GUARD) != 0U);
		shared_increment();
		hal_atomic_leave(cookie);
		worker_rounds[(uintptr_t)argument]++;
	}
	return NULL;
}

static void *
signal_main(void *argument)
{
	unsigned count;
	unsigned random;
	volatile int index;
	int number;

	(void)argument;
	count = 0;
	random = 12345U;
	while (!signals_done) {
		/* Picks the signal and the thread at random, so that handlers nest in each other. */
		random ^= random << 13;
		random ^= random >> 17;
		random ^= random << 5;
		number = SIGUSR1;
		if (!own_region_first && (random & 1U) != 0U)
			number = SIGUSR2;
		pthread_kill(workers[(random >> 8) % CPUS], number);
		count++;
		for (index = 0; index < 30; index++)
			;
	}
	return NULL;
}

/* Runs the workers and the signal thread; returns the number of region entries of the workers. */
static unsigned
run_workers(void)
{
	struct sigaction action;
	pthread_t signaller;
	unsigned total;
	unsigned index;

	memset(&action, 0, sizeof(action));
	action.sa_handler = handler_first;
	action.sa_flags = SA_RESTART;
	sigemptyset(&action.sa_mask);
	CHECK(sigaction(SIGUSR1, &action, NULL) == 0);
	action.sa_handler = handler_second;
	CHECK(sigaction(SIGUSR2, &action, NULL) == 0);

	atomic_guard = 0U;
	for (index = 0; index < CPUS; index++)
		CHECK(pthread_create(&workers[index], NULL, worker_main, (void *)(uintptr_t)index) == 0);
	CHECK(pthread_create(&signaller, NULL, signal_main, NULL) == 0);
	total = 0;
	for (index = 0; index < CPUS; index++) {
		CHECK(pthread_join(workers[index], NULL) == 0);
		total += worker_rounds[index];
	}
	signals_done = 1;
	CHECK(pthread_join(signaller, NULL) == 0);
	CHECK(atomic_guard == 0U);
	return total;
}

/* T8 */
static void
test_signals(void)
{
	unsigned total;

	own_region_first = 0;
	total = run_workers();
	printf("T8: rounds=%u shared=%u handled=%u nested=%u second_in_first=%u\n",
	    total, shared, handled, nested, second_in_first);
	CHECK(total == CPUS * ROUNDS);
	CHECK(shared == total + handled);
	CHECK(nested > 0U);
}

/* A watcher that ends the workers once enough second entries happened. */
static void *
watch_main(void *argument)
{
	(void)argument;
	while (!signals_done) {
		if (first_hits >= 1000U)
			stop_workers = 1;
		usleep(1000);
	}
	return NULL;
}

/* T9 */
static void
test_second_in_first(void)
{
	pthread_t watcher;
	unsigned total;

	own_region_first = 1;
	CHECK(pthread_create(&watcher, NULL, watch_main, NULL) == 0);
	total = run_workers();
	CHECK(pthread_join(watcher, NULL) == 0);
	printf("T9: rounds=%u shared=%u handled=%u first_hits=%u second_in_first=%u nested=%u\n",
	    total, shared, handled, first_hits, second_in_first, nested);
	CHECK(first_hits > 0U);
	CHECK(second_in_first == first_hits);
	CHECK(shared == total + handled);
}

int
main(int argc, char **argv)
{
	const char *name;

	CHECK(argc == 2);
	name = argv[1];
	if (strcmp(name, "T1") == 0)
		test_take_release();
	else if (strcmp(name, "T2") == 0)
		test_take_again();
	else if (strcmp(name, "T3") == 0)
		test_wait();
	else if (strcmp(name, "T4") == 0)
		test_release_other();
	else if (strcmp(name, "T5") == 0)
		test_abandon();
	else if (strcmp(name, "T6") == 0)
		test_nested_cookie();
	else if (strcmp(name, "T7") == 0)
		test_leave_trap();
	else if (strcmp(name, "T8") == 0)
		test_signals();
	else if (strcmp(name, "T9") == 0)
		test_second_in_first();
	else {
		printf("FAIL: unknown case %s\n", name);
		return 1;
	}
	printf("PASS %s\n", name);
	return 0;
}
