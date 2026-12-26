/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that fork() acquires and releases the Stage-2 libc locks
 * (locale_cache_lock, account_lock, utmp_lock, log_lock) in the required order
 * when threads exist, skips them in single-threaded processes (signal-handler
 * fork safety), releases them on failed fork, and resets syslog's
 * dropped_messages to 0 in the child.
 */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* How many forks the concurrent contention phase performs. */
#define FORK_ROUNDS 60

/* Seconds a child or signal-fork gets before SIGALRM declares a lock stall. */
#define TIMEOUT_SECONDS 3

/* Minimal pthread.c internal state needed by extracted __pthread_fork_*. */
#define KERN_SYS_fork		1
#define KERN_SYS_thread_self	2

struct atfork_handler {
	void (*prepare)(void);
	void (*parent)(void);
	void (*child)(void);
};

struct pthread_tcb {
	pthread_t tid;
	struct pthread_tcb *next;
	struct pthread_tcb *detached_next;
	unsigned detached;
};

static struct atfork_handler atfork_handlers[2];
static unsigned atfork_count;
static unsigned atfork_active_count;
static unsigned atfork_heap_held;
static volatile uint32_t threads_created;
static volatile uint32_t atfork_lock;
static volatile uint32_t system_lock;
static volatile uint32_t registry_lock;
static volatile uint32_t heap_lock;
static volatile uint32_t environment_lock;
static volatile uint32_t key_lock;
static volatile uint32_t detached_lock;
static volatile uint32_t detached_generation;
static unsigned detached_reaper_started;
static pthread_t detached_reaper_tid;
static struct pthread_tcb *detached_head;
static struct pthread_tcb *tcb_list;
static volatile uint32_t __libc_program_threads = 1U;
void (*__libc_system_fork_child)(void);

extern void __stdio_fork_child(void) __attribute__((weak));
extern void __libc_sigev_fork_child(void) __attribute__((weak));
extern void __stdlib_fork_prepare(void) __attribute__((weak));
extern void __stdlib_fork_parent(void) __attribute__((weak));
extern void __stdlib_fork_child(void) __attribute__((weak));
static void __random_fork_lock(void) { }
static void __random_fork_unlock(void) { }
static void __random48_fork_lock(void) { }
static void __random48_fork_unlock(void) { }
static void __locale_fork_lock(void) { }
static void __locale_fork_unlock(void) { }
extern void __locale_db_fork_lock(void) __attribute__((weak));
extern void __locale_db_fork_unlock(void) __attribute__((weak));
static void __resolver_fork_lock(void) { }
static void __resolver_fork_unlock(void) { }
static void __resolver_fork_child(void) { }
extern void __account_fork_lock(void) __attribute__((weak));
extern void __account_fork_unlock(void) __attribute__((weak));
extern void __utmpx_fork_lock(void) __attribute__((weak));
extern void __utmpx_fork_unlock(void) __attribute__((weak));
extern void __syslog_fork_lock(void) __attribute__((weak));
extern void __syslog_fork_unlock(void) __attribute__((weak));
extern void __syslog_fork_child(void) __attribute__((weak));

static void timezone_acquire(void) {}
static void timezone_release(void) {}
static void __libc_atomic_fork_prepare(void) {}
static void __libc_atomic_fork_parent(void) {}
static void __libc_atomic_fork_child(void) {}
static void alarm_fork_child(void) {}
static void __rtld_fork_prepare(void) {}
static void __rtld_fork_parent(void) {}
static void __rtld_fork_child(void) {}

#define RTLD_CALL(name)	__rtld_##name
#define ensure_main()	((void)0)
#define self_tcb()	((struct pthread_tcb *)NULL)

static void
word_lock(
	volatile uint32_t *word)
{
	while (__atomic_exchange_n(word, 1U, __ATOMIC_ACQUIRE) != 0U)
		;
}

static void
word_unlock(
	volatile uint32_t *word)
{
	__atomic_store_n(word, 0U, __ATOMIC_RELEASE);
}

/* Makes the next fork syscall fail with EAGAIN when non-zero. */
static int fail_next_fork;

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
	(void)a;
	(void)b;
	(void)c;
	(void)d;
	(void)e;
	(void)f;
	if (number == KERN_SYS_thread_self)
		return 0;
	if (fail_next_fork != 0) {
		fail_next_fork = 0;
		errno = EAGAIN;
		return -1;
	}
	return (intptr_t)fork();
}

#define fork zed_fork
#include FUNCTIONS_INC
#undef fork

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
locale_db_worker(
	void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		cache_lock();
		__atomic_fetch_or(&ready_mask, 1U << 0, __ATOMIC_RELEASE);
		cache_unlock();
	}
	return NULL;
}

static void *
account_worker(
	void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		(void)pthread_mutex_lock(&account_lock);
		__atomic_fetch_or(&ready_mask, 1U << 1, __ATOMIC_RELEASE);
		(void)pthread_mutex_unlock(&account_lock);
	}
	return NULL;
}

static void *
utmpx_worker(
	void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		(void)pthread_mutex_lock(&utmp_lock);
		__atomic_fetch_or(&ready_mask, 1U << 2, __ATOMIC_RELEASE);
		(void)pthread_mutex_unlock(&utmp_lock);
	}
	return NULL;
}

static void *
syslog_worker(
	void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&stop_workers, __ATOMIC_ACQUIRE)) {
		lock_log();
		dropped_messages = 7UL;
		__atomic_fetch_or(&ready_mask, 1U << 3, __ATOMIC_RELEASE);
		unlock_log();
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

/* Verifies single-threaded signal-handler fork does not deadlock when Stage-2 locks are held. */
static int
run_single_threaded_signal_fork_test(
	void)
{
	struct sigaction action;
	struct sigaction saved;
	pid_t child;

	__atomic_store_n(&threads_created, 0U, __ATOMIC_RELEASE);
	dropped_messages = 42UL;

	memset(&action, 0, sizeof(action));
	action.sa_handler = signal_fork_handler;
	sigemptyset(&action.sa_mask);
	if (sigaction(SIGUSR1, &action, &saved) != 0) {
		printf("FAIL: sigaction failed\n");
		return 1;
	}

	signal_fork_pid = -2;
	alarm(TIMEOUT_SECONDS);
	(void)pthread_mutex_lock(&account_lock);
	(void)pthread_mutex_lock(&utmp_lock);
	lock_log();
	cache_lock();
	(void)raise(SIGUSR1);
	cache_unlock();
	unlock_log();
	(void)pthread_mutex_unlock(&utmp_lock);
	(void)pthread_mutex_unlock(&account_lock);

	child = signal_fork_pid;
	if (child < 0) {
		alarm(0);
		(void)sigaction(SIGUSR1, &saved, NULL);
		printf("FAIL: single-threaded signal fork failed\n");
		return 1;
	}
	if (child == 0) {
		alarm(TIMEOUT_SECONDS);
		if (dropped_messages != 0UL)
			_exit(2);
		(void)pthread_mutex_lock(&account_lock);
		(void)pthread_mutex_unlock(&account_lock);
		(void)pthread_mutex_lock(&utmp_lock);
		(void)pthread_mutex_unlock(&utmp_lock);
		lock_log();
		unlock_log();
		cache_lock();
		cache_unlock();
		_exit(0);
	}

	(void)sigaction(SIGUSR1, &saved, NULL);
	if (reap_child(child, "single-thread-signal", 0) != 0) {
		alarm(0);
		return 1;
	}
	alarm(0);
	if (dropped_messages != 42UL) {
		printf("FAIL: parent dropped_messages changed (%lu != 42)\n", dropped_messages);
		return 1;
	}
	return 0;
}

/* Verifies a failed fork releases all 4 Stage-2 locks in the parent. */
static int
run_failed_fork_test(
	void)
{
	pid_t child;

	__atomic_store_n(&threads_created, 1U, __ATOMIC_RELEASE);
	fail_next_fork = 1;
	child = zed_fork();
	if (child >= 0) {
		printf("FAIL: simulated fork failure unexpectedly succeeded\n");
		return 1;
	}

	alarm(TIMEOUT_SECONDS);
	(void)pthread_mutex_lock(&account_lock);
	(void)pthread_mutex_unlock(&account_lock);
	(void)pthread_mutex_lock(&utmp_lock);
	(void)pthread_mutex_unlock(&utmp_lock);
	lock_log();
	unlock_log();
	cache_lock();
	cache_unlock();
	alarm(0);
	return 0;
}

/* Exercises fork() while all 4 workers continuously contend their locks. */
static int
run_concurrent_fork_test(
	void)
{
	pthread_t tids[4];
	unsigned round;
	unsigned i;
	pid_t child;
	int failed;

	__atomic_store_n(&threads_created, 1U, __ATOMIC_RELEASE);
	__atomic_store_n(&stop_workers, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&ready_mask, 0U, __ATOMIC_RELEASE);

	if (pthread_create(&tids[0], NULL, locale_db_worker, NULL) != 0 ||
	    pthread_create(&tids[1], NULL, account_worker, NULL) != 0 ||
	    pthread_create(&tids[2], NULL, utmpx_worker, NULL) != 0 ||
	    pthread_create(&tids[3], NULL, syslog_worker, NULL) != 0) {
		printf("FAIL: could not start workers\n");
		return 1;
	}

	while (__atomic_load_n(&ready_mask, __ATOMIC_ACQUIRE) != 0x0fU)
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
			if (dropped_messages != 0UL)
				_exit(2);
			(void)pthread_mutex_lock(&account_lock);
			(void)pthread_mutex_unlock(&account_lock);
			(void)pthread_mutex_lock(&utmp_lock);
			(void)pthread_mutex_unlock(&utmp_lock);
			lock_log();
			unlock_log();
			cache_lock();
			cache_unlock();
			_exit(0);
		}
		if (reap_child(child, "concurrent", round) != 0) {
			failed = 1;
			break;
		}
	}

	__atomic_store_n(&stop_workers, 1, __ATOMIC_RELEASE);
	for (i = 0; i < 4U; i++)
		pthread_join(tids[i], NULL);
	return failed;
}

int
main(
	void)
{
	int failures;

	failures = 0;
	failures += run_single_threaded_signal_fork_test();
	failures += run_failed_fork_test();
	failures += run_concurrent_fork_test();

	if (failures != 0)
		return 1;

	return 0;
}
