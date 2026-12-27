/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that fork() acquires and releases the Stage-1 leaf libc locks
 * (timezone, random, random48, locale, resolver counter) when threads exist,
 * skips them in single-threaded processes (signal-handler fork safety),
 * releases them on failed fork, and diverges resolver_counter in the child.
 */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* How many forks the concurrent contention phase performs. */
#define FORK_ROUNDS 60

/* Seconds a child or signal-fork gets before SIGALRM declares a lock stall. */
#define TIMEOUT_SECONDS 3

/* Constants and state used by extracted textdomain(). */
#define TEXTDOMAIN_MAX 64
static char current_textdomain[TEXTDOMAIN_MAX + 1] = "messages";

/* Stand-ins for libc symbols referenced by posix.c's fork(). */
#define KERN_SYS_fork 1
static volatile uint32_t __libc_program_threads = 1U;
static unsigned simulated_threads_created;

extern void __pthread_fork_prepare(void) __attribute__((weak));
extern void __pthread_fork_parent(void) __attribute__((weak));
extern void __pthread_fork_child(void) __attribute__((weak));
extern void __libc_sigev_fork_child(void) __attribute__((weak));
extern void __stdlib_fork_prepare(void) __attribute__((weak));
extern void __stdlib_fork_parent(void) __attribute__((weak));
extern void __stdlib_fork_child(void) __attribute__((weak));
extern void __random_fork_lock(void) __attribute__((weak));
extern void __random_fork_unlock(void) __attribute__((weak));
extern void __random48_fork_lock(void) __attribute__((weak));
extern void __random48_fork_unlock(void) __attribute__((weak));
extern void __locale_fork_lock(void) __attribute__((weak));
extern void __locale_fork_unlock(void) __attribute__((weak));
static void __locale_db_fork_lock(void) { }
static void __locale_db_fork_unlock(void) { }
extern void __resolver_fork_lock(void) __attribute__((weak));
extern void __resolver_fork_unlock(void) __attribute__((weak));
extern void __resolver_fork_child(void) __attribute__((weak));
static void __syslog_fork_child(void) { }

unsigned __libc_threads_created(void);

unsigned
__libc_threads_created(
	void)
{
	return simulated_threads_created;
}

static void __libc_atomic_fork_prepare(void) {}
static void __libc_atomic_fork_parent(void) {}
static void __libc_atomic_fork_child(void) {}
static void alarm_fork_child(void) {}

/* Makes the next fork syscall fail with EAGAIN when non-zero. */
static int fail_next_fork;

/* Deterministic clock stub so resolver query_id tests resolver_counter directly. */
static int
test_clock_gettime(
	clockid_t clk,
	struct timespec *ts)
{
	(void)clk;
	ts->tv_sec = 0;
	ts->tv_nsec = 0;
	return 0;
}

static intptr_t
call(
	int number,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d,
	uintptr_t e,
	uintptr_t f)
{
	(void)number;
	(void)a;
	(void)b;
	(void)c;
	(void)d;
	(void)e;
	(void)f;
	if (fail_next_fork != 0) {
		fail_next_fork = 0;
		errno = EAGAIN;
		return -1;
	}
	return (intptr_t)fork();
}

#define random		zed_random
#define srandom		zed_srandom
#define erand48		zed_erand48
#define nrand48		zed_nrand48
#define jrand48		zed_jrand48
#define drand48		zed_drand48
#define lrand48		zed_lrand48
#define mrand48		zed_mrand48
#define srand48		zed_srand48
#define textdomain	zed_textdomain
#define fork		zed_fork
#define clock_gettime	test_clock_gettime
#include FUNCTIONS_INC
#undef random
#undef srandom
#undef erand48
#undef nrand48
#undef jrand48
#undef drand48
#undef lrand48
#undef mrand48
#undef srand48
#undef textdomain
#undef fork
#undef clock_gettime

static volatile int stop_workers;
static volatile unsigned ready_mask;
static volatile pid_t signal_fork_pid;

static void
signal_fork_handler(
	int signo)
{
	(void)signo;
	signal_fork_pid = zed_fork();
}

static void *
tz_worker(
	void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		timezone_acquire();
		__atomic_fetch_or(&ready_mask, 1U << 0, __ATOMIC_RELEASE);
		timezone_release();
	}
	return NULL;
}

static void *
rand_worker(
	void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		(void)zed_random();
		zed_srandom(12345U);
		__atomic_fetch_or(&ready_mask, 1U << 1, __ATOMIC_RELEASE);
	}
	return NULL;
}

static void *
rand48_worker(
	void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		(void)zed_lrand48();
		zed_srand48(54321L);
		__atomic_fetch_or(&ready_mask, 1U << 2, __ATOMIC_RELEASE);
	}
	return NULL;
}

static void *
loc_worker(
	void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		(void)zed_textdomain("messages");
		__atomic_fetch_or(&ready_mask, 1U << 3, __ATOMIC_RELEASE);
	}
	return NULL;
}

static void *
res_worker(
	void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		(void)query_id("example.com");
		__atomic_fetch_or(&ready_mask, 1U << 4, __ATOMIC_RELEASE);
	}
	return NULL;
}

static int
reap_child(
	pid_t child,
	const char *phase,
	unsigned round)
{
	int status;
	pid_t waited;

	do {
		waited = waitpid(child, &status, 0);
	} while (waited < 0 && errno == EINTR);

	if (waited != child) {
		printf("FAIL: %s round %u: waitpid failed (%d)\n", phase, round, errno);
		return 1;
	}
	if (WIFSIGNALED(status)) {
		printf("FAIL: %s round %u: child killed by signal %d (lock stall)\n",
		       phase, round, WTERMSIG(status));
		return 1;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: %s round %u: child exited with status %d\n",
		       phase, round, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
		return 1;
	}
	return 0;
}

/* Verifies single-threaded signal-handler fork does not deadlock when locks are held. */
static int
run_single_threaded_signal_fork_test(
	void)
{
	struct sigaction action;
	struct sigaction saved;
	pid_t child;

	simulated_threads_created = 0U;
	memset(&action, 0, sizeof(action));
	action.sa_handler = signal_fork_handler;
	sigemptyset(&action.sa_mask);
	if (sigaction(SIGUSR1, &action, &saved) != 0) {
		printf("FAIL: sigaction failed\n");
		return 1;
	}

	signal_fork_pid = -2;
	alarm(TIMEOUT_SECONDS);
	timezone_acquire();
	lock_random();
	lock_state();
	locale_lock();
	(void)pthread_mutex_lock(&resolver_counter_lock);
	(void)raise(SIGUSR1);
	(void)pthread_mutex_unlock(&resolver_counter_lock);
	locale_unlock();
	unlock_state();
	unlock_random();
	timezone_release();

	child = signal_fork_pid;
	if (child < 0) {
		alarm(0);
		(void)sigaction(SIGUSR1, &saved, NULL);
		printf("FAIL: single-threaded signal fork failed\n");
		return 1;
	}
	if (child == 0) {
		alarm(TIMEOUT_SECONDS);
		timezone_acquire();
		timezone_release();
		(void)zed_random();
		(void)zed_lrand48();
		(void)zed_textdomain("messages");
		(void)query_id("example.com");
		_exit(0);
	}

	(void)sigaction(SIGUSR1, &saved, NULL);
	if (reap_child(child, "single-thread-signal", 0) != 0) {
		alarm(0);
		return 1;
	}
	alarm(0);
	return 0;
}

/* Verifies parent and child produce distinct resolver query IDs after fork(). */
static int
run_resolver_divergence_test(
	void)
{
	int pipefd[2];
	uint16_t parent_id;
	uint16_t child_id;
	pid_t child;

	simulated_threads_created = 1U;
	(void)query_id("warmup.example");
	if (pipe(pipefd) != 0) {
		printf("FAIL: pipe failed\n");
		return 1;
	}

	child = zed_fork();
	if (child < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		printf("FAIL: divergence fork failed\n");
		return 1;
	}
	if (child == 0) {
		alarm(TIMEOUT_SECONDS);
		close(pipefd[0]);
		child_id = query_id("same.example");
		if (write(pipefd[1], &child_id, sizeof(child_id)) != (ssize_t)sizeof(child_id))
			_exit(2);
		close(pipefd[1]);
		_exit(0);
	}

	close(pipefd[1]);
	parent_id = query_id("same.example");
	if (read(pipefd[0], &child_id, sizeof(child_id)) != (ssize_t)sizeof(child_id)) {
		close(pipefd[0]);
		printf("FAIL: short read from resolver divergence pipe\n");
		return 1;
	}
	close(pipefd[0]);
	if (reap_child(child, "resolver-divergence", 0) != 0)
		return 1;

	if (parent_id == child_id) {
		printf("FAIL: parent and child resolver query_id identical (0x%04x)\n", parent_id);
		return 1;
	}
	return 0;
}

/* Verifies a failed fork releases all 5 locks in the parent. */
static int
run_failed_fork_test(
	void)
{
	pid_t child;

	simulated_threads_created = 1U;
	fail_next_fork = 1;
	child = zed_fork();
	if (child >= 0) {
		printf("FAIL: simulated fork failure unexpectedly succeeded\n");
		return 1;
	}

	alarm(TIMEOUT_SECONDS);
	timezone_acquire();
	timezone_release();
	(void)zed_random();
	(void)zed_lrand48();
	(void)zed_textdomain("messages");
	(void)query_id("after-fail.example");
	alarm(0);
	return 0;
}

/* Exercises fork() while all 5 workers continuously contend their locks. */
static int
run_concurrent_fork_test(
	void)
{
	pthread_t tids[5];
	unsigned round;
	unsigned i;
	pid_t child;
	int failed;

	simulated_threads_created = 1U;
	__atomic_store_n(&stop_workers, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&ready_mask, 0U, __ATOMIC_RELEASE);

	if (pthread_create(&tids[0], NULL, tz_worker, NULL) != 0 ||
	    pthread_create(&tids[1], NULL, rand_worker, NULL) != 0 ||
	    pthread_create(&tids[2], NULL, rand48_worker, NULL) != 0 ||
	    pthread_create(&tids[3], NULL, loc_worker, NULL) != 0 ||
	    pthread_create(&tids[4], NULL, res_worker, NULL) != 0) {
		printf("FAIL: could not start workers\n");
		return 1;
	}

	while (__atomic_load_n(&ready_mask, __ATOMIC_ACQUIRE) != 0x1fU)
		sched_yield();

	failed = 0;
	for (round = 0; round < FORK_ROUNDS; round++) {
		child = zed_fork();
		if (child < 0) {
			printf("FAIL: concurrent round %u: fork failed (%d)\n", round, errno);
			failed = 1;
			break;
		}
		if (child == 0) {
			alarm(TIMEOUT_SECONDS);
			timezone_acquire();
			timezone_release();
			(void)zed_random();
			(void)zed_lrand48();
			if (zed_textdomain("messages") == NULL)
				_exit(2);
			(void)query_id("child.example");
			_exit(0);
		}
		if (reap_child(child, "concurrent", round) != 0) {
			failed = 1;
			break;
		}
	}

	__atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
	for (i = 0; i < 5U; i++)
		pthread_join(tids[i], NULL);
	return failed;
}

int
main(
	void)
{
	int failures;

	(void)saved_state;
	failures = 0;
	failures += run_single_threaded_signal_fork_test();
	failures += run_resolver_divergence_test();
	failures += run_failed_fork_test();
	failures += run_concurrent_fork_test();

	if (failures != 0)
		return 1;

	return 0;
}
