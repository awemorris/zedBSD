/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test and microbenchmark for POSIX semaphores in src/libc/semaphore.c.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * Matches include/uapi/usync.h and include/libc/semaphore.h without pulling in
 * zedBSD public headers on the Linux host.
 */
#define KERN_SYS_usync			100U
#define KERN_USYNC_WAIT			0U
#define KERN_USYNC_WAKE			1U
#define KERN_USYNC_PRIVATE		0x0001U
#define KERN_USYNC_CANCELABLE		0x0002U
#define KERN_USYNC_ABSTIME		0x0004U
#define KERN_USYNC_CLOCK_REALTIME	0x0008U

#define ZB_SEM_VALUE_MAX		2147483647U

typedef struct {
	volatile uint32_t value;
	volatile uint32_t waiters;
	volatile uint32_t guard;
	uint32_t pshared;
	uint32_t magic;
} zb_sem_t;

#define sem_t zb_sem_t
#define SEM_VALUE_MAX ZB_SEM_VALUE_MAX
#define sem_init zb_sem_init
#define sem_destroy zb_sem_destroy
#define sem_trywait zb_sem_trywait
#define sem_wait zb_sem_wait
#define sem_timedwait zb_sem_timedwait
#define sem_clockwait zb_sem_clockwait
#define sem_post zb_sem_post
#define sem_getvalue zb_sem_getvalue

/* Thread-local cancellation simulation hooks for the host test. */
static __thread int host_cancel_enabled;
static __thread int host_cancel_pending;

/* Post-CAS trap state for verifying sem_post never touches sem after CAS. */
static volatile uint32_t *trap_value_address;
static void *trap_page_address;
static size_t trap_page_size;

/* Hook for deterministic wake-handoff testing. */
static volatile int handoff_inject_eintr;
static volatile int handoff_eintr_fired;

/* Shared state for the async-signal-safety test. */
static zb_sem_t *signal_test_sem;
static volatile sig_atomic_t signal_posts_done;
static volatile int signal_sender_stop;

/* Context for the 4-poster / 4-waiter stress test. */
struct stress_ctx {
	zb_sem_t *sem;
	unsigned posts_per_thread;
	volatile uint32_t total_posted;
	volatile uint32_t total_acquired;
	volatile uint32_t producers_done;
	volatile uint32_t eintr_seen;
	volatile uint32_t etimedout_seen;
};

/* Context for the ASan destroy-immediately-after-wait test. */
struct destroy_race_ctx {
	zb_sem_t *sem;
	volatile uint32_t ready;
};

/* Layout of the shared mapping for cross-process semaphore wait/post. */
struct shared_sem_region {
	zb_sem_t sem;
	volatile uint32_t child_ready;
	volatile uint32_t child_done;
};

/* Context for the wake-handoff test. */
struct handoff_ctx {
	zb_sem_t *sem;
	volatile uint32_t entered;
	volatile uint32_t acquired;
	volatile uint32_t got_eintr;
	int inject_eintr;
};

/* Forward declarations. */
static int real_cas_u32(volatile uint32_t *ptr, uint32_t *expected, uint32_t desired, int weak, int succ, int fail);
static int trap_cas_u32(volatile uint32_t *ptr, uint32_t *expected, uint32_t desired, int weak, int succ, int fail);
static intptr_t __syscall6(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f);
static intptr_t syscall_result(intptr_t value);
void __pthread_cancel_point(void) __attribute__((weak));
int __pthread_cancel_enabled(void) __attribute__((weak));
static void sigusr1_post_handler(int signo);
static void sigusr2_noop_handler(int signo);
static void *signal_sender_worker(void *argument);
static void *stress_poster_worker(void *argument);
static void *stress_waiter_worker(void *argument);
static void *destroy_race_waiter(void *argument);
static void *busy_waiter_worker(void *argument);
static void *cancel_waiter_worker(void *argument);
static void *handoff_waiter_worker(void *argument);
static uint64_t monotonic_ns(void);
static int test_signal_handler_reentrancy(void);
static int test_stress_post_equals_wait(void);
static int test_destroy_after_wait(void);
static int test_post_no_read_after_cas(void);
static int test_edge_cases_and_pshared(void);
static int test_wake_handoff(void);
static int test_sticky_waiter_bit_two_waiters(void);
static int run_benchmark(void);

/* Executes the real atomic compare-and-exchange before macro interception. */
static int
real_cas_u32(
	volatile uint32_t *ptr,
	uint32_t *expected,
	uint32_t desired,
	int weak,
	int succ,
	int fail)
{
	/* Performs the real CAS operation. */
	return __atomic_compare_exchange_n(ptr, expected, desired, weak, succ, fail);
}

/* Intercepts CAS on the trapped semaphore to unmap/protect the page right after CAS. */
static int
trap_cas_u32(
	volatile uint32_t *ptr,
	uint32_t *expected,
	uint32_t desired,
	int weak,
	int succ,
	int fail)
{
	int ok;

	/* Executes the CAS first. */
	ok = real_cas_u32(ptr, expected, desired, weak, succ, fail);

	/* Immediately revokes access to the semaphore page once CAS succeeds. */
	if (ok != 0 && ptr == trap_value_address && trap_page_address != NULL)
		(void)mprotect(trap_page_address, trap_page_size, PROT_NONE);

	/* Reports whether the CAS succeeded. */
	return ok;
}

/* Translates zedBSD KERN_SYS_usync calls to Linux futex syscalls. */
static intptr_t
__syscall6(
	uint32_t number,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d,
	uintptr_t e,
	uintptr_t f)
{
	int op;
	long result;
	uint32_t val3;

	if (number != KERN_SYS_usync)
		return -ENOSYS;

	/* Handles wait operations with optional absolute timeout and cancellation. */
	if (b == KERN_USYNC_WAIT) {
		if ((f & KERN_USYNC_CANCELABLE) != 0 &&
		    __atomic_load_n(&host_cancel_pending, __ATOMIC_ACQUIRE) != 0)
			return -EINTR;

		if (__atomic_load_n(&handoff_inject_eintr, __ATOMIC_ACQUIRE) != 0) {
			/* Waits briefly until a post arrives, then simulates EINTR. */
			struct timespec tiny;

			tiny.tv_sec = 0;
			tiny.tv_nsec = 20 * 1000 * 1000L;
			(void)nanosleep(&tiny, NULL);
			__atomic_store_n(&handoff_inject_eintr, 0, __ATOMIC_RELEASE);
			__atomic_store_n(&handoff_eintr_fired, 1, __ATOMIC_RELEASE);
			return -EINTR;
		}

		if (d != 0 && (f & KERN_USYNC_ABSTIME) != 0) {
			op = FUTEX_WAIT_BITSET;
			if ((f & KERN_USYNC_PRIVATE) != 0)
				op |= FUTEX_PRIVATE_FLAG;
			if ((f & KERN_USYNC_CLOCK_REALTIME) != 0)
				op |= FUTEX_CLOCK_REALTIME;

			val3 = FUTEX_BITSET_MATCH_ANY;
			result = syscall(SYS_futex, (uint32_t *)a, op, (uint32_t)c,
					 (const struct timespec *)d, NULL, val3);
		} else {
			op = FUTEX_WAIT;
			if ((f & KERN_USYNC_PRIVATE) != 0)
				op |= FUTEX_PRIVATE_FLAG;

			result = syscall(SYS_futex, (uint32_t *)a, op, (uint32_t)c,
					 (const struct timespec *)d, NULL, 0);
		}

		if (result < 0)
			return -(intptr_t)errno;

		return 0;
	}

	/* Handles wake operations. */
	if (b == KERN_USYNC_WAKE) {
		op = FUTEX_WAKE;
		if ((f & KERN_USYNC_PRIVATE) != 0)
			op |= FUTEX_PRIVATE_FLAG;

		result = syscall(SYS_futex, (uint32_t *)a, op, (int)e, NULL, NULL, 0);
		if (result < 0)
			return -(intptr_t)errno;

		return (intptr_t)result;
	}

	/* Rejects unknown usync sub-operations. */
	return -EINVAL;
}

/* Converts a negative errno syscall return into -1 and errno. */
static intptr_t
syscall_result(
	intptr_t value)
{
	/* Stores positive errno on negative return. */
	if (value < 0) {
		errno = (int)(-value);
		return -1;
	}

	/* Succeeded. */
	return value;
}

/* Simulates a pthread cancellation point for the host test. */
void
__pthread_cancel_point(
	void)
{
	/* Exits the thread when cancellation is enabled and pending. */
	if (host_cancel_enabled != 0 &&
	    __atomic_load_n(&host_cancel_pending, __ATOMIC_ACQUIRE) != 0)
		pthread_exit(PTHREAD_CANCELED);
}

/* Reports whether simulated cancellation is enabled on this thread. */
int
__pthread_cancel_enabled(
	void)
{
	/* Returns the current thread's cancelability state. */
	return host_cancel_enabled;
}

#ifdef SEM_DEFINES_BODY
#include SEM_DEFINES_BODY
#endif

static int sem_wait_common(sem_t *sem, clockid_t clock, const struct timespec *absolute);
static void cancel_point(void);
static int sem_usync_wait(sem_t *sem, const struct timespec *timeout, clockid_t clock);
static uintptr_t cancelable_flag(void);
static void sem_usync_wake(sem_t *sem, int pshared);
#ifdef SEM_LOCK_BODY
static void sem_lock(sem_t *sem);
static void sem_unlock(sem_t *sem);
#endif

#define __atomic_compare_exchange_n(ptr, exp, des, wk, sc, fl) \
	trap_cas_u32((ptr), (exp), (des), (wk), (sc), (fl))

#include SEM_INIT_BODY
#include SEM_DESTROY_BODY
#include SEM_TRYWAIT_BODY
#include SEM_WAIT_BODY
#include SEM_TIMEDWAIT_BODY
#include SEM_CLOCKWAIT_BODY
#include SEM_POST_BODY
#include SEM_GETVALUE_BODY
#ifdef SEM_LOCK_BODY
#include SEM_LOCK_BODY
#include SEM_UNLOCK_BODY
#endif
#include SEM_WAIT_COMMON_BODY
#include SEM_CANCEL_POINT_BODY
#include SEM_USYNC_WAIT_BODY
#include SEM_CANCELABLE_FLAG_BODY
#include SEM_USYNC_WAKE_BODY

#undef __atomic_compare_exchange_n

/* Signal handler that posts the semaphore under test. */
static void
sigusr1_post_handler(
	int signo)
{
	(void)signo;

	/* Calls sem_post directly from signal context. */
	if (signal_test_sem != NULL) {
		if (zb_sem_post(signal_test_sem) == 0)
			signal_posts_done++;
	}
}

/* Empty signal handler used to interrupt sem_wait with EINTR. */
static void
sigusr2_noop_handler(
	int signo)
{
	(void)signo;
}

/* Continuously sends SIGUSR1 to the target thread until told to stop. */
static void *
signal_sender_worker(
	void *argument)
{
	pthread_t target;

	target = *(pthread_t *)argument;

	/* Delivers SIGUSR1 repeatedly to hit the main thread mid-trywait/post. */
	while (__atomic_load_n(&signal_sender_stop, __ATOMIC_ACQUIRE) == 0) {
		(void)pthread_kill(target, SIGUSR1);
		sched_yield();
	}

	/* Succeeded. */
	return NULL;
}

/* Posts the semaphore a fixed number of times in the stress test. */
static void *
stress_poster_worker(
	void *argument)
{
	struct stress_ctx *ctx;
	unsigned i;

	ctx = (struct stress_ctx *)argument;

	/* Performs all assigned posts. */
	for (i = 0; i < ctx->posts_per_thread; i++) {
		if (zb_sem_post(ctx->sem) != 0)
			return (void *)(intptr_t)1;

		(void)__atomic_fetch_add(&ctx->total_posted, 1U, __ATOMIC_RELAXED);
	}

	/* Succeeded. */
	return NULL;
}

/* Acquires tokens using mixed sem_wait and sem_timedwait under signals. */
static void *
stress_waiter_worker(
	void *argument)
{
	struct stress_ctx *ctx;
	struct timespec deadline;
	unsigned iter;
	int result;

	ctx = (struct stress_ctx *)argument;
	iter = 0;

	/* Drains tokens until all producers finish and the semaphore is empty. */
	for (;;) {
		iter++;
		if ((iter & 3U) == 0 ||
		    __atomic_load_n(&ctx->producers_done, __ATOMIC_ACQUIRE) != 0) {
			(void)clock_gettime(CLOCK_MONOTONIC, &deadline);
			deadline.tv_nsec += 500 * 1000L;
			if (deadline.tv_nsec >= 1000000000L) {
				deadline.tv_sec++;
				deadline.tv_nsec -= 1000000000L;
			}
			result = zb_sem_clockwait(ctx->sem, CLOCK_MONOTONIC, &deadline);
		} else {
			result = zb_sem_wait(ctx->sem);
		}

		if (result == 0) {
			(void)__atomic_fetch_add(&ctx->total_acquired, 1U, __ATOMIC_RELAXED);
			continue;
		}

		if (errno == EINTR) {
			(void)__atomic_fetch_add(&ctx->eintr_seen, 1U, __ATOMIC_RELAXED);
			continue;
		}

		if (errno == ETIMEDOUT) {
			(void)__atomic_fetch_add(&ctx->etimedout_seen, 1U, __ATOMIC_RELAXED);
			if (__atomic_load_n(&ctx->producers_done, __ATOMIC_ACQUIRE) != 0) {
				if (zb_sem_trywait(ctx->sem) == 0) {
					(void)__atomic_fetch_add(&ctx->total_acquired, 1U, __ATOMIC_RELAXED);
					continue;
				}
				if (errno == EAGAIN)
					break;
			}
			continue;
		}

		return (void *)(intptr_t)errno;
	}

	/* Succeeded. */
	return NULL;
}

/* Waits on a heap-allocated semaphore and immediately destroys and frees it. */
static void *
destroy_race_waiter(
	void *argument)
{
	struct destroy_race_ctx *ctx;

	ctx = (struct destroy_race_ctx *)argument;
	__atomic_store_n(&ctx->ready, 1U, __ATOMIC_RELEASE);

	/* Blocks until posted, then destroys and frees the semaphore at once. */
	if (zb_sem_wait(ctx->sem) != 0)
		return (void *)(intptr_t)1;

	if (zb_sem_destroy(ctx->sem) != 0)
		return (void *)(intptr_t)2;

	free(ctx->sem);

	/* Succeeded. */
	return NULL;
}

/* Blocks on a semaphore so the main thread can check EBUSY on sem_destroy. */
static void *
busy_waiter_worker(
	void *argument)
{
	zb_sem_t *sem;

	sem = (zb_sem_t *)argument;

	/* Blocks until the main thread posts. */
	if (zb_sem_wait(sem) != 0)
		return (void *)(intptr_t)1;

	/* Succeeded. */
	return NULL;
}

/* Waits with simulated cancellation enabled so cancel unwinds waiter accounting. */
static void *
cancel_waiter_worker(
	void *argument)
{
	zb_sem_t *sem;

	sem = (zb_sem_t *)argument;
	host_cancel_enabled = 1;
	__atomic_store_n(&host_cancel_pending, 1, __ATOMIC_RELEASE);

	/* Should be canceled inside sem_wait without leaking sem->waiters. */
	(void)zb_sem_wait(sem);
	return NULL;
}

/* Waits on a semaphore for the deterministic wake-handoff test. */
static void *
handoff_waiter_worker(
	void *argument)
{
	struct handoff_ctx *ctx;
	int result;

	ctx = (struct handoff_ctx *)argument;
	if (ctx->inject_eintr != 0)
		__atomic_store_n(&handoff_inject_eintr, 1, __ATOMIC_RELEASE);

	__atomic_store_n(&ctx->entered, 1U, __ATOMIC_RELEASE);

	/* Waits for a token or simulated EINTR. */
	result = zb_sem_wait(ctx->sem);
	if (result == 0) {
		__atomic_store_n(&ctx->acquired, 1U, __ATOMIC_RELEASE);
	} else if (errno == EINTR) {
		__atomic_store_n(&ctx->got_eintr, 1U, __ATOMIC_RELEASE);
	}

	/* Succeeded. */
	return NULL;
}

/* Returns current monotonic clock time in nanoseconds. */
static uint64_t
monotonic_ns(
	void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Tests sem_post from a signal handler interrupting trywait/post 100,000 times. */
static int
test_signal_handler_reentrancy(
	void)
{
	zb_sem_t sem;
	struct sigaction sa;
	struct sigaction old_sa;
	pthread_t sender;
	pthread_t self;
	unsigned i;
	int value;

	if (zb_sem_init(&sem, 0, 0) != 0) {
		fprintf(stderr, "FAIL signal_reentrancy: sem_init failed\n");
		return 1;
	}

	signal_test_sem = &sem;
	signal_posts_done = 0;
	__atomic_store_n(&signal_sender_stop, 0, __ATOMIC_RELEASE);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sigusr1_post_handler;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGUSR1, &sa, &old_sa) != 0) {
		fprintf(stderr, "FAIL signal_reentrancy: sigaction failed\n");
		return 1;
	}

	self = pthread_self();
	if (pthread_create(&sender, NULL, signal_sender_worker, &self) != 0) {
		fprintf(stderr, "FAIL signal_reentrancy: pthread_create failed\n");
		(void)sigaction(SIGUSR1, &old_sa, NULL);
		return 1;
	}

	/* Runs 100,000 post + trywait pairs while SIGUSR1 posts re-entrantly. */
	for (i = 0; i < 100000U; i++) {
		if (zb_sem_post(&sem) != 0) {
			fprintf(stderr, "FAIL signal_reentrancy: sem_post failed\n");
			break;
		}
		if (zb_sem_trywait(&sem) != 0) {
			fprintf(stderr, "FAIL signal_reentrancy: sem_trywait failed\n");
			break;
		}
	}

	__atomic_store_n(&signal_sender_stop, 1, __ATOMIC_RELEASE);
	(void)pthread_join(sender, NULL);
	(void)sigaction(SIGUSR1, &old_sa, NULL);
	signal_test_sem = NULL;

	/* Confirms the final count matches the number of handler posts. */
	if (zb_sem_getvalue(&sem, &value) != 0 || value != (int)signal_posts_done ||
	    signal_posts_done == 0) {
		fprintf(stderr, "FAIL signal_reentrancy: value=%d, handler_posts=%d\n",
			value, (int)signal_posts_done);
		return 1;
	}

	(void)zb_sem_destroy(&sem);

	/* Succeeded: async-signal-safe sem_post did not deadlock or lose counts. */
	return 0;
}

/* Tests 4 posters and 4 waiters with timeouts and signals; verifies exact conservation. */
static int
test_stress_post_equals_wait(
	void)
{
	zb_sem_t sem;
	struct stress_ctx ctx;
	struct sigaction sa;
	struct sigaction old_sa;
	pthread_t posters[4];
	pthread_t waiters[4];
	void *res;
	unsigned i;
	int value;

	if (zb_sem_init(&sem, 0, 0) != 0) {
		fprintf(stderr, "FAIL stress: sem_init failed\n");
		return 1;
	}

	memset(&ctx, 0, sizeof(ctx));
	ctx.sem = &sem;
	ctx.posts_per_thread = 10000U;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sigusr2_noop_handler;
	sigemptyset(&sa.sa_mask);
	(void)sigaction(SIGUSR2, &sa, &old_sa);

	for (i = 0; i < 4; i++) {
		if (pthread_create(&waiters[i], NULL, stress_waiter_worker, &ctx) != 0) {
			fprintf(stderr, "FAIL stress: waiter create failed\n");
			return 1;
		}
	}

	for (i = 0; i < 4; i++) {
		if (pthread_create(&posters[i], NULL, stress_poster_worker, &ctx) != 0) {
			fprintf(stderr, "FAIL stress: poster create failed\n");
			return 1;
		}
	}

	/* Sends periodic SIGUSR2 signals to waiters while posters run. */
	for (i = 0; i < 200; i++) {
		(void)pthread_kill(waiters[i & 3U], SIGUSR2);
		sched_yield();
	}

	for (i = 0; i < 4; i++)
		(void)pthread_join(posters[i], &res);

	__atomic_store_n(&ctx.producers_done, 1U, __ATOMIC_RELEASE);

	/* Interrupts any waiter still blocked in unbounded sem_wait. */
	for (i = 0; i < 200; i++) {
		unsigned j;
		struct timespec tiny;

		for (j = 0; j < 4; j++)
			(void)pthread_kill(waiters[j], SIGUSR2);
		if (__atomic_load_n(&sem.waiters, __ATOMIC_ACQUIRE) == 0 &&
		    __atomic_load_n(&ctx.total_acquired, __ATOMIC_ACQUIRE) ==
		    __atomic_load_n(&ctx.total_posted, __ATOMIC_ACQUIRE))
			break;
		tiny.tv_sec = 0;
		tiny.tv_nsec = 1000 * 1000L;
		(void)nanosleep(&tiny, NULL);
	}

	for (i = 0; i < 4; i++) {
		(void)pthread_join(waiters[i], &res);
		if (res != NULL) {
			fprintf(stderr, "FAIL stress: waiter %u returned error\n", i);
			(void)sigaction(SIGUSR2, &old_sa, NULL);
			return 1;
		}
	}

	(void)sigaction(SIGUSR2, &old_sa, NULL);

	/* Verifies total posts equal total acquisitions and no sleepers remain. */
	if (zb_sem_getvalue(&sem, &value) != 0 || value != 0 ||
	    sem.waiters != 0 ||
	    ctx.total_posted != ctx.total_acquired) {
		fprintf(stderr, "FAIL stress: posted=%u acquired=%u value=%d waiters=%u\n",
			ctx.total_posted, ctx.total_acquired, value, sem.waiters);
		return 1;
	}

	(void)zb_sem_destroy(&sem);

	/* Succeeded: all tokens accounted for and no sleeper left behind. */
	return 0;
}

/* Exercises immediate destroy+free after sem_wait returns under ASan. */
static int
test_destroy_after_wait(
	void)
{
	unsigned i;
	struct destroy_race_ctx ctx;
	pthread_t waiter;
	void *res;

	/* Repeats wait/post/destroy+free to expose any post-CAS use-after-free. */
	for (i = 0; i < 500; i++) {
		ctx.sem = (zb_sem_t *)malloc(sizeof(*ctx.sem));
		if (ctx.sem == NULL) {
			fprintf(stderr, "FAIL destroy_race: malloc failed\n");
			return 1;
		}

		if (zb_sem_init(ctx.sem, 0, 0) != 0) {
			fprintf(stderr, "FAIL destroy_race: init failed\n");
			free(ctx.sem);
			return 1;
		}

		__atomic_store_n(&ctx.ready, 0U, __ATOMIC_RELEASE);
		if (pthread_create(&waiter, NULL, destroy_race_waiter, &ctx) != 0) {
			fprintf(stderr, "FAIL destroy_race: create failed\n");
			free(ctx.sem);
			return 1;
		}

		while (__atomic_load_n(&ctx.ready, __ATOMIC_ACQUIRE) == 0)
			sched_yield();

		if (zb_sem_post(ctx.sem) != 0) {
			fprintf(stderr, "FAIL destroy_race: post failed\n");
			(void)pthread_join(waiter, NULL);
			return 1;
		}

		(void)pthread_join(waiter, &res);
		if (res != NULL) {
			fprintf(stderr, "FAIL destroy_race: waiter failed\n");
			return 1;
		}
	}

	/* Succeeded: no use-after-free on destroy after wait. */
	return 0;
}

/* Deterministically verifies sem_post never reads any sem_t field after CAS. */
static int
test_post_no_read_after_cas(
	void)
{
	size_t pagesize;
	void *page;
	pid_t pid;
	int status;

	pagesize = (size_t)sysconf(_SC_PAGESIZE);
	page = mmap(NULL, pagesize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (page == MAP_FAILED) {
		fprintf(stderr, "FAIL post_no_read: mmap failed\n");
		return 1;
	}

	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "FAIL post_no_read: fork failed\n");
		(void)munmap(page, pagesize);
		return 1;
	}

	if (pid == 0) {
		zb_sem_t *sem;

		sem = (zb_sem_t *)page;
		if (zb_sem_init(sem, 0, 0) != 0)
			_exit(10);

		/* Sets bit 31 as if a waiter had slept on this semaphore. */
		sem->value = 0x80000000U;

		trap_value_address = &sem->value;
		trap_page_address = page;
		trap_page_size = pagesize;

		if (zb_sem_post(sem) != 0)
			_exit(11);

		_exit(0);
	}

	(void)waitpid(pid, &status, 0);
	(void)munmap(page, pagesize);

	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "FAIL post_no_read: sem_post touched sem after CAS (status=%d)\n", status);
		return 1;
	}

	/* Succeeded: sem_post did not touch sem_t memory after CAS. */
	return 0;
}

/* Tests EOVERFLOW, getvalue bit stripping, destroy EBUSY, pshared, and cancel. */
static int
test_edge_cases_and_pshared(
	void)
{
	zb_sem_t sem;
	int value;
	pthread_t waiter;
	void *res;
	struct timespec delay;
	struct shared_sem_region *region;
	pid_t pid;
	int status;

	/* Verifies SEM_VALUE_MAX overflow returns EOVERFLOW. */
	if (zb_sem_init(&sem, 0, ZB_SEM_VALUE_MAX) != 0) {
		fprintf(stderr, "FAIL edge: init(SEM_VALUE_MAX) failed\n");
		return 1;
	}

	if (zb_sem_post(&sem) != -1 || errno != EOVERFLOW) {
		fprintf(stderr, "FAIL edge: post at SEM_VALUE_MAX did not return EOVERFLOW\n");
		return 1;
	}

	if (zb_sem_getvalue(&sem, &value) != 0 || value != (int)ZB_SEM_VALUE_MAX) {
		fprintf(stderr, "FAIL edge: getvalue at max returned %d\n", value);
		return 1;
	}

	(void)zb_sem_destroy(&sem);

	/* Verifies destroy returns EBUSY while a waiter is blocked and getvalue strips bit 31. */
	if (zb_sem_init(&sem, 0, 0) != 0) {
		fprintf(stderr, "FAIL edge: init(0) failed\n");
		return 1;
	}

	if (pthread_create(&waiter, NULL, busy_waiter_worker, &sem) != 0) {
		fprintf(stderr, "FAIL edge: busy waiter create failed\n");
		return 1;
	}

	delay.tv_sec = 0;
	delay.tv_nsec = 5 * 1000 * 1000L;
	while (__atomic_load_n(&sem.waiters, __ATOMIC_ACQUIRE) == 0)
		(void)nanosleep(&delay, NULL);

	if (zb_sem_destroy(&sem) != -1 || errno != EBUSY) {
		fprintf(stderr, "FAIL edge: destroy with waiter did not return EBUSY\n");
		(void)zb_sem_post(&sem);
		(void)pthread_join(waiter, NULL);
		return 1;
	}

	if (zb_sem_getvalue(&sem, &value) != 0 || value != 0) {
		fprintf(stderr, "FAIL edge: getvalue with waiter bit returned %d (expected 0)\n", value);
		(void)zb_sem_post(&sem);
		(void)pthread_join(waiter, NULL);
		return 1;
	}

	if (zb_sem_post(&sem) != 0) {
		fprintf(stderr, "FAIL edge: post to busy waiter failed\n");
		(void)pthread_join(waiter, NULL);
		return 1;
	}

	(void)pthread_join(waiter, &res);

	/* Verifies getvalue still strips sticky bit 31 after post. */
	if (zb_sem_post(&sem) != 0 || zb_sem_getvalue(&sem, &value) != 0 || value != 1) {
		fprintf(stderr, "FAIL edge: getvalue after sticky bit returned %d (expected 1)\n", value);
		return 1;
	}

	(void)zb_sem_trywait(&sem);

	/* Verifies cancellation rolls back waiter count. */
	if (pthread_create(&waiter, NULL, cancel_waiter_worker, &sem) != 0) {
		fprintf(stderr, "FAIL edge: cancel waiter create failed\n");
		return 1;
	}

	(void)pthread_join(waiter, &res);
	if (res != PTHREAD_CANCELED || __atomic_load_n(&sem.waiters, __ATOMIC_ACQUIRE) != 0) {
		fprintf(stderr, "FAIL edge: cancel left waiters=%u\n", sem.waiters);
		return 1;
	}

	(void)zb_sem_destroy(&sem);

	/* Verifies cross-process shared semaphore via MAP_SHARED mmap. */
	region = (struct shared_sem_region *)mmap(NULL, sizeof(*region),
						  PROT_READ | PROT_WRITE,
						  MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (region == MAP_FAILED) {
		fprintf(stderr, "FAIL edge: mmap failed\n");
		return 1;
	}

	memset(region, 0, sizeof(*region));
	if (zb_sem_init(&region->sem, 1, 0) != 0) {
		fprintf(stderr, "FAIL edge: shared sem_init failed\n");
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "FAIL edge: fork failed\n");
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	if (pid == 0) {
		__atomic_store_n(&region->child_ready, 1U, __ATOMIC_RELEASE);
		if (zb_sem_wait(&region->sem) != 0)
			_exit(20);
		__atomic_store_n(&region->child_done, 1U, __ATOMIC_RELEASE);
		_exit(0);
	}

	while (__atomic_load_n(&region->child_ready, __ATOMIC_ACQUIRE) == 0)
		(void)nanosleep(&delay, NULL);

	delay.tv_nsec = 30 * 1000 * 1000L;
	(void)nanosleep(&delay, NULL);

	if (zb_sem_post(&region->sem) != 0) {
		fprintf(stderr, "FAIL edge: shared sem_post failed\n");
		(void)kill(pid, SIGKILL);
		(void)waitpid(pid, &status, 0);
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	(void)waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
	    __atomic_load_n(&region->child_done, __ATOMIC_ACQUIRE) == 0) {
		fprintf(stderr, "FAIL edge: shared child failed (status=%d)\n", status);
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	(void)zb_sem_destroy(&region->sem);
	(void)munmap(region, sizeof(*region));

	/* Succeeded: all edge cases and cross-process tests passed. */
	return 0;
}

/* Verifies that a waiter exiting via EINTR hands off a pending wake to the next sleeper. */
static int
test_wake_handoff(
	void)
{
	zb_sem_t sem;
	struct handoff_ctx w1;
	struct handoff_ctx w2;
	pthread_t t1;
	pthread_t t2;
	struct timespec delay;
	int elapsed_ms;

	if (zb_sem_init(&sem, 0, 0) != 0) {
		fprintf(stderr, "FAIL handoff: init failed\n");
		return 1;
	}

	memset(&w1, 0, sizeof(w1));
	memset(&w2, 0, sizeof(w2));
	w1.sem = &sem;
	w1.inject_eintr = 0;
	w2.sem = &sem;
	w2.inject_eintr = 1;
	__atomic_store_n(&handoff_inject_eintr, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&handoff_eintr_fired, 0, __ATOMIC_RELEASE);

	/* Starts w1 which sleeps in futex wait. */
	if (pthread_create(&t1, NULL, handoff_waiter_worker, &w1) != 0) {
		fprintf(stderr, "FAIL handoff: create w1 failed\n");
		return 1;
	}

	delay.tv_sec = 0;
	delay.tv_nsec = 10 * 1000 * 1000L;
	while (__atomic_load_n(&sem.waiters, __ATOMIC_ACQUIRE) == 0)
		(void)nanosleep(&delay, NULL);

	(void)nanosleep(&delay, NULL);

	/* Starts w2 which receives a simulated EINTR while a count is available. */
	if (pthread_create(&t2, NULL, handoff_waiter_worker, &w2) != 0) {
		fprintf(stderr, "FAIL handoff: create w2 failed\n");
		return 1;
	}

	while (__atomic_load_n(&w2.entered, __ATOMIC_ACQUIRE) == 0)
		(void)nanosleep(&delay, NULL);

	/* Increments count directly without waking w1 so only w2's handoff can wake w1. */
	(void)__atomic_fetch_add(&sem.value, 1U, __ATOMIC_RELEASE);

	/* Waits for w2 to hit EINTR and hand off the wake to w1. */
	elapsed_ms = 0;
	while (elapsed_ms < 1500) {
		if (__atomic_load_n(&w1.acquired, __ATOMIC_ACQUIRE) != 0)
			break;
		(void)nanosleep(&delay, NULL);
		elapsed_ms += 10;
	}

	(void)pthread_join(t2, NULL);

	if (__atomic_load_n(&w1.acquired, __ATOMIC_ACQUIRE) == 0) {
		fprintf(stderr, "FAIL handoff: w1 was not woken by w2's EINTR handoff\n");
		(void)zb_sem_post(&sem);
		(void)pthread_join(t1, NULL);
		return 1;
	}

	(void)pthread_join(t1, NULL);
	(void)zb_sem_destroy(&sem);

	/* Succeeded: wake handoff woke the remaining waiter. */
	return 0;
}

/* Verifies that two back-to-back posts wake both of two sleeping waiters. */
static int
test_sticky_waiter_bit_two_waiters(
	void)
{
	zb_sem_t sem;
	struct handoff_ctx w1;
	struct handoff_ctx w2;
	pthread_t t1;
	pthread_t t2;
	struct timespec delay;
	int elapsed_ms;

	if (zb_sem_init(&sem, 0, 0) != 0) {
		fprintf(stderr, "FAIL sticky_bit: init failed\n");
		return 1;
	}

	memset(&w1, 0, sizeof(w1));
	memset(&w2, 0, sizeof(w2));
	w1.sem = &sem;
	w2.sem = &sem;

	/* Parks two waiters on the empty semaphore. */
	if (pthread_create(&t1, NULL, handoff_waiter_worker, &w1) != 0 ||
	    pthread_create(&t2, NULL, handoff_waiter_worker, &w2) != 0) {
		fprintf(stderr, "FAIL sticky_bit: thread create failed\n");
		return 1;
	}

	delay.tv_sec = 0;
	delay.tv_nsec = 10 * 1000 * 1000L;
	while (__atomic_load_n(&sem.waiters, __ATOMIC_ACQUIRE) < 2U)
		(void)nanosleep(&delay, NULL);

	delay.tv_nsec = 20 * 1000 * 1000L;
	(void)nanosleep(&delay, NULL);

	/* Posts twice in succession; both sleepers must be woken. */
	if (zb_sem_post(&sem) != 0 || zb_sem_post(&sem) != 0) {
		fprintf(stderr, "FAIL sticky_bit: post failed\n");
		return 1;
	}

	delay.tv_nsec = 10 * 1000 * 1000L;
	elapsed_ms = 0;
	while (elapsed_ms < 1500) {
		if (__atomic_load_n(&w1.acquired, __ATOMIC_ACQUIRE) != 0 &&
		    __atomic_load_n(&w2.acquired, __ATOMIC_ACQUIRE) != 0)
			break;
		(void)nanosleep(&delay, NULL);
		elapsed_ms += 10;
	}

	if (__atomic_load_n(&w1.acquired, __ATOMIC_ACQUIRE) == 0 ||
	    __atomic_load_n(&w2.acquired, __ATOMIC_ACQUIRE) == 0) {
		fprintf(stderr, "FAIL sticky_bit: lost wake (w1=%u w2=%u value=0x%x)\n",
			w1.acquired, w2.acquired, sem.value);
		(void)zb_sem_post(&sem);
		(void)zb_sem_post(&sem);
		(void)pthread_join(t1, NULL);
		(void)pthread_join(t2, NULL);
		return 1;
	}

	(void)pthread_join(t1, NULL);
	(void)pthread_join(t2, NULL);
	(void)zb_sem_destroy(&sem);

	/* Succeeded: sticky waiter bit ensured both sleepers woke. */
	return 0;
}

/* Measures uncontended and post-contention sem_post and sem_trywait latency. */
static int
run_benchmark(
	void)
{
	zb_sem_t sem;
	const unsigned iters = 200000U;
	uint64_t t0;
	uint64_t t1;
	unsigned i;
	pthread_t waiter;
	struct timespec delay;

	if (zb_sem_init(&sem, 0, 0) != 0)
		return 1;

	/* Measures uncontended sem_post + sem_trywait before any waiter sleeps. */
	t0 = monotonic_ns();
	for (i = 0; i < iters; i++) {
		(void)zb_sem_post(&sem);
		(void)zb_sem_trywait(&sem);
	}
	t1 = monotonic_ns();
	printf("BENCH uncontended post+trywait: %.1f ns/pair (%u iters)\n",
	       (double)(t1 - t0) / (double)iters, iters);

	/* Measures uncontended sem_post alone. */
	t0 = monotonic_ns();
	for (i = 0; i < iters; i++)
		(void)zb_sem_post(&sem);
	t1 = monotonic_ns();
	printf("BENCH uncontended post: %.1f ns/op\n", (double)(t1 - t0) / (double)iters);

	/* Measures uncontended sem_trywait alone. */
	t0 = monotonic_ns();
	for (i = 0; i < iters; i++)
		(void)zb_sem_trywait(&sem);
	t1 = monotonic_ns();
	printf("BENCH uncontended trywait: %.1f ns/op\n", (double)(t1 - t0) / (double)iters);

	/* Forces one waiter to sleep so the sticky waiter bit is set (post-contention). */
	if (pthread_create(&waiter, NULL, busy_waiter_worker, &sem) != 0)
		return 1;

	delay.tv_sec = 0;
	delay.tv_nsec = 5 * 1000 * 1000L;
	while (__atomic_load_n(&sem.waiters, __ATOMIC_ACQUIRE) == 0)
		(void)nanosleep(&delay, NULL);

	(void)zb_sem_post(&sem);
	(void)pthread_join(waiter, NULL);

	/* Measures post-contention sem_post + sem_trywait. */
	t0 = monotonic_ns();
	for (i = 0; i < iters; i++) {
		(void)zb_sem_post(&sem);
		(void)zb_sem_trywait(&sem);
	}
	t1 = monotonic_ns();
	printf("BENCH post-contention post+trywait: %.1f ns/pair (%u iters)\n",
	       (double)(t1 - t0) / (double)iters, iters);

	/* Measures post-contention sem_post alone. */
	t0 = monotonic_ns();
	for (i = 0; i < iters; i++)
		(void)zb_sem_post(&sem);
	t1 = monotonic_ns();
	printf("BENCH post-contention post: %.1f ns/op\n", (double)(t1 - t0) / (double)iters);

	/* Measures post-contention sem_trywait alone. */
	t0 = monotonic_ns();
	for (i = 0; i < iters; i++)
		(void)zb_sem_trywait(&sem);
	t1 = monotonic_ns();
	printf("BENCH post-contention trywait: %.1f ns/op\n", (double)(t1 - t0) / (double)iters);

	(void)zb_sem_destroy(&sem);
	return 0;
}

/*
 * Runs all semaphore host tests or the microbenchmark when given --bench.
 */
int
main(
	int argc,
	char **argv)
{
	int failures;

	if (argc > 1 && strcmp(argv[1], "--bench") == 0)
		return run_benchmark();

	failures = 0;

	/* Runs all semaphore correctness and race checks. */
	failures += test_signal_handler_reentrancy();
	failures += test_stress_post_equals_wait();
	failures += test_destroy_after_wait();
	failures += test_post_no_read_after_cas();
	failures += test_edge_cases_and_pshared();
	failures += test_wake_handoff();
	failures += test_sticky_waiter_bit_two_waiters();

	if (failures != 0) {
		printf("semaphore-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: all semaphore host tests passed. */
	printf("semaphore-host-test: PASS\n");
	return 0;
}
