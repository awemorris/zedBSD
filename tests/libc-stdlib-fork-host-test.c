/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that fork() acquires stdlib-extra.c's handler_lock and random_lock
 * before the copy and releases them in both parent and child, re-seeds the
 * child's fallback random state, preserves exit-handler count and order across
 * concurrent registration/finalization, and releases both locks on failed fork.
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

/* How many forks the concurrent stress phase performs. */
#define FORK_ROUNDS 100

/* How many fixed handlers the main thread registers to verify count and order. */
#define MAIN_HANDLER_COUNT 16U

/* How many handlers each worker batch registers (exceeds first static block of 64). */
#define WORKER_BATCH_COUNT 80U

/* Seconds a forked child gets before SIGALRM declares a lock stall. */
#define CHILD_TIMEOUT_SECONDS 3

/* Stand-ins for libc symbols referenced by posix.c's fork(). */
#define KERN_SYS_fork 1
static volatile uint32_t __libc_program_threads = 1U;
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
extern void __resolver_fork_lock(void) __attribute__((weak));
extern void __resolver_fork_unlock(void) __attribute__((weak));
extern void __resolver_fork_child(void) __attribute__((weak));
static void timezone_acquire(void) {}
static void timezone_release(void) {}

/* Simulated pthread threads_created flag controlled per test phase. */
static unsigned simulated_threads_created;

unsigned __libc_threads_created(void);

unsigned
__libc_threads_created(
	void)
{
	return simulated_threads_created;
}

static void __pthread_fork_prepare(void);
static void __pthread_fork_parent(void);
static void __pthread_fork_child(void);
static void __libc_atomic_fork_prepare(void);
static void __libc_atomic_fork_parent(void);
static void __libc_atomic_fork_child(void);
static void alarm_fork_child(void);

/* Makes the next fork syscall fail with EAGAIN when non-zero. */
static int fail_next_fork;

/* Records hook-order violations when non-zero. */
static int check_hook_order;
static int hook_order_errors;

/* Routes posix.c's fork syscall to the host fork() or a simulated failure. */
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

/* Forces arc4random_buf() to enter fallback_random() and take random_lock. */
static int
test_getentropy(
	void *buffer,
	size_t length)
{
	(void)buffer;
	(void)length;
	errno = ENOSYS;
	return -1;
}

/* Host libc's memset_explicit may not be visible on all glibc versions. */
static void
test_memset_explicit(
	void *dest,
	int value,
	size_t length)
{
	volatile unsigned char *bytes;
	size_t index;

	bytes = (volatile unsigned char *)dest;
	for (index = 0; index < length; index++)
		bytes[index] = (unsigned char)value;
}

/* Renames the extracted libc functions so they do not clash with host libc. */
#define atexit				zed_atexit
#define __cxa_atexit			zed___cxa_atexit
#define __cxa_finalize			zed___cxa_finalize
#define at_quick_exit			zed_at_quick_exit
#define __libc_run_exit_handlers	zed___libc_run_exit_handlers
#define __libc_run_quick_exit_handlers	zed___libc_run_quick_exit_handlers
#define arc4random_buf			zed_arc4random_buf
#define arc4random			zed_arc4random
#define arc4random_uniform		zed_arc4random_uniform
#define fork				zed_fork
#define getentropy			test_getentropy
#define memset_explicit			test_memset_explicit
#include FUNCTIONS_INC
#undef atexit
#undef __cxa_atexit
#undef __cxa_finalize
#undef at_quick_exit
#undef __libc_run_exit_handlers
#undef __libc_run_quick_exit_handlers
#undef arc4random_buf
#undef arc4random
#undef arc4random_uniform
#undef fork
#undef getentropy
#undef memset_explicit

/* Verifies stdlib locks are not yet held when pthread prepare handlers run. */
static void
__pthread_fork_prepare(
	void)
{
	if (check_hook_order != 0) {
		if (__atomic_load_n(&handler_lock, __ATOMIC_ACQUIRE) != 0U ||
		    __atomic_load_n(&random_lock, __ATOMIC_ACQUIRE) != 0U)
			hook_order_errors++;
	}
}

/* Verifies stdlib locks are already released before pthread parent handlers run. */
static void
__pthread_fork_parent(
	void)
{
	if (check_hook_order != 0) {
		if (__atomic_load_n(&handler_lock, __ATOMIC_ACQUIRE) != 0U ||
		    __atomic_load_n(&random_lock, __ATOMIC_ACQUIRE) != 0U)
			hook_order_errors++;
	}
}

/* Verifies stdlib locks are already released before pthread child handlers run. */
static void
__pthread_fork_child(
	void)
{
	if (check_hook_order != 0) {
		if (__atomic_load_n(&handler_lock, __ATOMIC_ACQUIRE) != 0U ||
		    __atomic_load_n(&random_lock, __ATOMIC_ACQUIRE) != 0U)
			hook_order_errors++;
	}
}

/* Verifies stdlib locks are held before atomic-runtime prepare runs. */
static void
__libc_atomic_fork_prepare(
	void)
{
	if (check_hook_order != 0) {
		if (__atomic_load_n(&handler_lock, __ATOMIC_ACQUIRE) == 0U ||
		    __atomic_load_n(&random_lock, __ATOMIC_ACQUIRE) == 0U)
			hook_order_errors++;
	}
}

/* Verifies stdlib locks are still held when atomic-runtime parent runs. */
static void
__libc_atomic_fork_parent(
	void)
{
	if (check_hook_order != 0) {
		if (__atomic_load_n(&handler_lock, __ATOMIC_ACQUIRE) == 0U ||
		    __atomic_load_n(&random_lock, __ATOMIC_ACQUIRE) == 0U)
			hook_order_errors++;
	}
}

/* Verifies stdlib locks are still held when atomic-runtime child runs. */
static void
__libc_atomic_fork_child(
	void)
{
	if (check_hook_order != 0) {
		if (__atomic_load_n(&handler_lock, __ATOMIC_ACQUIRE) == 0U ||
		    __atomic_load_n(&random_lock, __ATOMIC_ACQUIRE) == 0U)
			hook_order_errors++;
	}
}

static void
alarm_fork_child(
	void)
{
}

/* Distinct owner handles for main-thread and worker-thread registrations. */
static char main_owner;
static char worker_owner;

/* Signals worker threads to stop after the fork rounds complete. */
static volatile int stop_workers;

/* Signals that each worker has begun executing at least one iteration. */
static volatile int atexit_worker_ready;
static volatile int random_worker_ready;

/* Per-child log of main_owner handler invocations. */
static unsigned main_run_order[MAIN_HANDLER_COUNT * 2U];
static unsigned main_run_count;

/* Empty exit handler registered during simple checks. */
static void
noop_handler(
	void)
{
}

/* Records each main-thread handler invocation in the child. */
static void
record_main_handler(
	void *argument)
{
	unsigned id;

	id = (unsigned)(uintptr_t)argument;
	if (main_run_count < MAIN_HANDLER_COUNT * 2U)
		main_run_order[main_run_count] = id;
	main_run_count++;
}

/* Worker handler that verifies its argument is intact. */
static void
worker_handler(
	void *argument)
{
	if (argument != &worker_owner)
		_exit(9);
}

/* Continuously registers (> 64 to trigger doubling) and finalizes worker handlers. */
static void *
atexit_worker(
	void *argument)
{
	unsigned count;

	(void)argument;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		for (count = 0; count < WORKER_BATCH_COUNT; count++)
			(void)zed___cxa_atexit(worker_handler, &worker_owner, &worker_owner);
		__atomic_store_n(&atexit_worker_ready, 1, __ATOMIC_RELEASE);
		zed___cxa_finalize(&worker_owner);
	}
	return NULL;
}

/* Continuously draws bytes through fallback_random() to contend random_lock. */
static void *
random_worker(
	void *argument)
{
	unsigned char buffer[256];

	(void)argument;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		zed_arc4random_buf(buffer, sizeof(buffer));
		__atomic_store_n(&random_worker_ready, 1, __ATOMIC_RELEASE);
	}
	return NULL;
}

/* Waits for a child process and checks that it exited cleanly with status 0. */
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

/* Verifies hook ordering and that parent and child produce distinct fallback streams. */
static int
run_random_divergence_and_order_test(
	void)
{
	int pipefd[2];
	unsigned char warmup[32];
	unsigned char parent_bytes[32];
	unsigned char child_bytes[32];
	ssize_t nread;
	pid_t child;

	/* Seeds the fallback generator in the parent before forking. */
	zed_arc4random_buf(warmup, sizeof(warmup));

	if (pipe(pipefd) != 0) {
		printf("FAIL: pipe failed\n");
		return 1;
	}

	hook_order_errors = 0;
	check_hook_order = 1;
	child = zed_fork();
	check_hook_order = 0;

	if (child < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		printf("FAIL: divergence fork failed (%d)\n", errno);
		return 1;
	}

	if (child == 0) {
		alarm(CHILD_TIMEOUT_SECONDS);
		close(pipefd[0]);
		if (hook_order_errors != 0)
			_exit(4);
		zed_arc4random_buf(child_bytes, sizeof(child_bytes));
		if (write(pipefd[1], child_bytes, sizeof(child_bytes)) != (ssize_t)sizeof(child_bytes))
			_exit(5);
		close(pipefd[1]);
		_exit(0);
	}

	close(pipefd[1]);
	zed_arc4random_buf(parent_bytes, sizeof(parent_bytes));
	nread = read(pipefd[0], child_bytes, sizeof(child_bytes));
	close(pipefd[0]);

	if (reap_child(child, "divergence-and-order", 0) != 0)
		return 1;

	if (hook_order_errors != 0) {
		printf("FAIL: parent fork hook order mismatch (%d errors)\n", hook_order_errors);
		return 1;
	}

	if (nread != (ssize_t)sizeof(child_bytes)) {
		printf("FAIL: short read from child pipe\n");
		return 1;
	}

	if (memcmp(parent_bytes, child_bytes, sizeof(parent_bytes)) == 0) {
		printf("FAIL: parent and child fallback random output are identical\n");
		return 1;
	}

	return 0;
}

/* Verifies that a failed fork releases both locks so the parent can still call atexit and random. */
static int
run_failed_fork_test(
	void)
{
	pid_t child;
	unsigned char bytes[32];

	hook_order_errors = 0;
	check_hook_order = 1;
	fail_next_fork = 1;
	child = zed_fork();
	check_hook_order = 0;

	if (child >= 0) {
		printf("FAIL: simulated fork failure unexpectedly succeeded\n");
		return 1;
	}

	if (hook_order_errors != 0) {
		printf("FAIL: failed-fork hook order mismatch (%d errors)\n", hook_order_errors);
		return 1;
	}

	alarm(CHILD_TIMEOUT_SECONDS);
	if (zed_atexit(noop_handler) != 0) {
		printf("FAIL: parent atexit failed after failed fork\n");
		return 1;
	}
	zed___libc_run_exit_handlers();
	zed_arc4random_buf(bytes, sizeof(bytes));
	alarm(0);
	return 0;
}

/* Exercises fork() while atexit (with doubling/finalization) and fallback random workers spin. */
static int
run_concurrent_fork_test(
	void)
{
	pthread_t atexit_tid;
	pthread_t random_tid;
	unsigned round;
	unsigned index;
	pid_t child;
	unsigned char bytes[64];
	int failed;

	/* Registers a known sequence of main_owner handlers before starting contention. */
	for (index = 0; index < MAIN_HANDLER_COUNT; index++) {
		if (zed___cxa_atexit(record_main_handler, (void *)(uintptr_t)index, &main_owner) != 0) {
			printf("FAIL: could not register main handler %u\n", index);
			return 1;
		}
	}

	__atomic_store_n(&stop_workers, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&atexit_worker_ready, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&random_worker_ready, 0, __ATOMIC_RELEASE);

	if (pthread_create(&atexit_tid, NULL, atexit_worker, NULL) != 0) {
		printf("FAIL: could not start atexit worker\n");
		return 1;
	}
	if (pthread_create(&random_tid, NULL, random_worker, NULL) != 0) {
		__atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
		pthread_join(atexit_tid, NULL);
		printf("FAIL: could not start random worker\n");
		return 1;
	}

	/* Waits until both workers are actively contending their locks. */
	while (!__atomic_load_n(&atexit_worker_ready, __ATOMIC_ACQUIRE) ||
	       !__atomic_load_n(&random_worker_ready, __ATOMIC_ACQUIRE)) {
		sched_yield();
	}

	failed = 0;
	for (round = 0; round < FORK_ROUNDS; round++) {
		child = zed_fork();
		if (child < 0) {
			printf("FAIL: concurrent round %u: fork failed (%d)\n", round, errno);
			failed = 1;
			break;
		}
		if (child == 0) {
			alarm(CHILD_TIMEOUT_SECONDS);
			main_run_count = 0;
			zed___libc_run_exit_handlers();

			/* Every main_owner handler must have run exactly once, newest first. */
			if (main_run_count != MAIN_HANDLER_COUNT)
				_exit(2);
			for (index = 0; index < MAIN_HANDLER_COUNT; index++) {
				if (main_run_order[index] != MAIN_HANDLER_COUNT - 1U - index)
					_exit(3);
			}

			/* Registering and draining again after exit-handler run must still work. */
			if (zed_atexit(noop_handler) != 0)
				_exit(4);
			zed___libc_run_exit_handlers();
			zed_arc4random_buf(bytes, sizeof(bytes));
			_exit(0);
		}
		if (reap_child(child, "concurrent", round) != 0) {
			failed = 1;
			break;
		}
	}

	__atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
	pthread_join(atexit_tid, NULL);
	pthread_join(random_tid, NULL);
	zed___cxa_finalize(&main_owner);
	return failed;
}

/* Holds the pid returned by zed_fork() inside the SIGUSR1 handler. */
static volatile pid_t signal_fork_pid;

/* Signal handler that calls zed_fork() while a stdlib lock is held. */
static void
signal_fork_handler(
	int signo)
{
	(void)signo;
	signal_fork_pid = zed_fork();
}

/*
 * Verifies that a single-threaded process (threads_created == 0) holding
 * handler_lock or random_lock does not deadlock when a signal handler calls
 * fork(), that both parent and child resume and complete their atexit handlers
 * in exact count and order, and that child fallback random still diverges.
 */
static int
run_single_threaded_signal_fork_test(
	void)
{
	struct sigaction action;
	struct sigaction saved;
	unsigned index;
	int pipefd[2];
	unsigned char warmup[32];
	unsigned char parent_bytes[32];
	unsigned char child_bytes[32];
	ssize_t nread;
	pid_t child;

	simulated_threads_created = 0U;

	memset(&action, 0, sizeof(action));
	action.sa_handler = signal_fork_handler;
	sigemptyset(&action.sa_mask);
	if (sigaction(SIGUSR1, &action, &saved) != 0) {
		printf("FAIL: sigaction failed\n");
		return 1;
	}

	/* Part A: signal forks while handler_lock is held by this single thread. */
	for (index = 0; index < MAIN_HANDLER_COUNT; index++) {
		if (zed___cxa_atexit(record_main_handler, (void *)(uintptr_t)index, &main_owner) != 0) {
			printf("FAIL: single-threaded register %u failed\n", index);
			(void)sigaction(SIGUSR1, &saved, NULL);
			return 1;
		}
	}

	signal_fork_pid = -2;
	alarm(CHILD_TIMEOUT_SECONDS);
	lock_handlers();
	(void)raise(SIGUSR1);
	unlock_handlers();

	child = signal_fork_pid;
	if (child < 0) {
		alarm(0);
		printf("FAIL: single-threaded signal fork (handler_lock) failed\n");
		(void)sigaction(SIGUSR1, &saved, NULL);
		return 1;
	}

	if (child == 0) {
		alarm(CHILD_TIMEOUT_SECONDS);
		main_run_count = 0;
		zed___libc_run_exit_handlers();
		if (main_run_count != MAIN_HANDLER_COUNT)
			_exit(2);
		for (index = 0; index < MAIN_HANDLER_COUNT; index++) {
			if (main_run_order[index] != MAIN_HANDLER_COUNT - 1U - index)
				_exit(3);
		}
		_exit(0);
	}

	if (reap_child(child, "single-thread-handler-lock", 0) != 0) {
		alarm(0);
		(void)sigaction(SIGUSR1, &saved, NULL);
		return 1;
	}
	alarm(0);

	main_run_count = 0;
	zed___libc_run_exit_handlers();
	if (main_run_count != MAIN_HANDLER_COUNT) {
		printf("FAIL: parent single-thread handler count %u != %u\n",
		       main_run_count, MAIN_HANDLER_COUNT);
		(void)sigaction(SIGUSR1, &saved, NULL);
		return 1;
	}
	for (index = 0; index < MAIN_HANDLER_COUNT; index++) {
		if (main_run_order[index] != MAIN_HANDLER_COUNT - 1U - index) {
			printf("FAIL: parent single-thread handler order mismatch at %u\n", index);
			(void)sigaction(SIGUSR1, &saved, NULL);
			return 1;
		}
	}

	/* Part B: signal forks while random_lock is held; child stream must still diverge. */
	zed_arc4random_buf(warmup, sizeof(warmup));
	if (pipe(pipefd) != 0) {
		printf("FAIL: pipe failed\n");
		(void)sigaction(SIGUSR1, &saved, NULL);
		return 1;
	}

	signal_fork_pid = -2;
	alarm(CHILD_TIMEOUT_SECONDS);
	while (__atomic_exchange_n(&random_lock, 1U, __ATOMIC_ACQUIRE) != 0)
		;
	(void)raise(SIGUSR1);
	__atomic_store_n(&random_lock, 0U, __ATOMIC_RELEASE);

	child = signal_fork_pid;
	if (child < 0) {
		alarm(0);
		close(pipefd[0]);
		close(pipefd[1]);
		printf("FAIL: single-threaded signal fork (random_lock) failed\n");
		(void)sigaction(SIGUSR1, &saved, NULL);
		return 1;
	}

	if (child == 0) {
		alarm(CHILD_TIMEOUT_SECONDS);
		close(pipefd[0]);
		zed_arc4random_buf(child_bytes, sizeof(child_bytes));
		if (write(pipefd[1], child_bytes, sizeof(child_bytes)) != (ssize_t)sizeof(child_bytes))
			_exit(5);
		close(pipefd[1]);
		_exit(0);
	}

	close(pipefd[1]);
	zed_arc4random_buf(parent_bytes, sizeof(parent_bytes));
	nread = read(pipefd[0], child_bytes, sizeof(child_bytes));
	close(pipefd[0]);
	(void)sigaction(SIGUSR1, &saved, NULL);

	if (reap_child(child, "single-thread-random-lock", 0) != 0) {
		alarm(0);
		return 1;
	}
	alarm(0);

	if (nread != (ssize_t)sizeof(child_bytes)) {
		printf("FAIL: single-thread short read from child pipe\n");
		return 1;
	}
	if (memcmp(parent_bytes, child_bytes, sizeof(parent_bytes)) == 0) {
		printf("FAIL: single-thread parent and child fallback random output are identical\n");
		return 1;
	}

	return 0;
}

int
main(
	void)
{
	int failures;

	failures = 0;
	failures += run_single_threaded_signal_fork_test();
	simulated_threads_created = 1U;
	failures += run_random_divergence_and_order_test();
	failures += run_failed_fork_test();
	failures += run_concurrent_fork_test();

	if (failures != 0)
		return 1;

	return 0;
}
