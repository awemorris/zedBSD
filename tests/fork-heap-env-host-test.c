/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test and latency benchmark for fork() serialization of the heap and
 * environment locks in src/libc/pthread.c, exercising the real zedBSD heap
 * allocator (src/libc/heap.c) across concurrent threads and forks.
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

#include "src/libc/heap.h"

#define ATFORK_MAX		16U
#define KERN_SYS_thread_self	1U
#define TEST_ENV_SLOTS		32U
#define TRACE_CAP		64U

/* Atfork handler record matching src/libc/pthread.c. */
struct atfork_handler {
	void (*prepare)(void);
	void (*parent)(void);
	void (*child)(void);
};

/* Minimal TCB stub matching fields touched by __pthread_fork_child. */
struct pthread_tcb {
	pthread_t tid;
	struct pthread_tcb *next;
	struct pthread_tcb *detached_next;
	unsigned detached;
};

/* Lock-order trace event tags. */
enum trace_event {
	EV_LOCK_ATFORK = 1,
	EV_UNLOCK_ATFORK,
	EV_LOCK_SYSTEM,
	EV_UNLOCK_SYSTEM,
	EV_LOCK_ENV,
	EV_UNLOCK_ENV,
	EV_LOCK_HEAP,
	EV_UNLOCK_HEAP,
	EV_RTLD_PREPARE,
	EV_RTLD_PARENT,
	EV_RTLD_CHILD,
	EV_ATOMIC_PREPARE,
	EV_ATOMIC_PARENT,
	EV_ATOMIC_CHILD,
	EV_SYSTEM_CHILD,
	EV_STDIO_CHILD,
	EV_USER_PREPARE,
	EV_USER_PARENT,
	EV_USER_CHILD
};

/* Internal lock words matching src/libc/pthread.c. */
static volatile uint32_t registry_lock;
static volatile uint32_t heap_lock;
static volatile uint32_t environment_lock;
static volatile uint32_t key_lock;
static volatile uint32_t detached_lock;
static volatile uint32_t detached_generation;
static struct pthread_tcb *detached_head;
static unsigned detached_reaper_started;
static pthread_t detached_reaper_tid;
static volatile uint32_t atfork_lock;
static volatile uint32_t system_lock;
static struct atfork_handler atfork_handlers[ATFORK_MAX];
static unsigned atfork_count;
static unsigned atfork_active_count;
static unsigned atfork_heap_held;
static volatile uint32_t threads_created = 1U;
static struct pthread_tcb main_tcb;
static struct pthread_tcb *tcb_list;

/* Fork hooks referenced by __pthread_fork_*. */
void (*__libc_system_fork_child)(void);
static void __account_fork_lock(void) { }
static void __account_fork_unlock(void) { }
static void __utmpx_fork_lock(void) { }
static void __utmpx_fork_unlock(void) { }
static void __syslog_fork_lock(void) { }
static void __syslog_fork_unlock(void) { }

/* Trace state for lock-order and negative guard checks. */
static int trace_enabled;
static enum trace_event trace_buf[TRACE_CAP];
static unsigned trace_len;
static int child_locks_zero_before_rtld;
static int child_locks_zero_before_system;
static int child_locks_zero_before_user;
static int atfork_cb_ran_prepare;
static int atfork_cb_ran_parent;
static int atfork_cb_ran_child;

/* Dedicated zedBSD heap instance exercised by the stress and benchmark tests. */
static struct heap_allocator test_heap;
static struct heap_memory_ops test_heap_ops;
static uint8_t *test_heap_arena;
static size_t test_heap_arena_size;
static size_t test_heap_arena_used;

/* Simulated environment table protected by environment_lock and backed by test_heap. */
static char *env_slots[TEST_ENV_SLOTS];

/* Shared worker control for stress and 512 MiB fork wait benchmarks. */
static volatile int workers_stop;
static volatile uint64_t bench_wait_max_ns;
static volatile uint64_t bench_wait_sum_ns;
static volatile uint64_t bench_wait_ops;
static volatile uint64_t bench_wait_over_100us;

/* Forward declarations. */
static void trace_push(enum trace_event ev);
static void word_lock(volatile uint32_t *word);
static void word_unlock(volatile uint32_t *word);
static void ensure_main(void);
static struct pthread_tcb *self_tcb(void);
static intptr_t call(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f);
static void __rtld_fork_prepare(void);
static void __rtld_fork_parent(void);
static void __rtld_fork_child(void);
static void __libc_atomic_fork_prepare(void);
static void __libc_atomic_fork_parent(void);
static void __libc_atomic_fork_child(void);
static void test_system_fork_child(void);
void __stdio_fork_child(void);
static size_t test_heap_grow(void *context, void *end, size_t minimum_size);
static size_t test_heap_map(void *context, size_t minimum, void **start);
static size_t test_heap_map_at(void *context, void *address, size_t minimum);
static int test_heap_unmap(void *context, void *address, size_t size);
static size_t test_heap_shrink(void *context, void *end, size_t amount);
static void init_test_heap(void);
static void *zb_malloc(size_t size);
static void zb_free(void *ptr);
static int zb_setenv(unsigned slot, const char *val);
static int zb_getenv_check(unsigned slot);
static pid_t zb_fork(void);
static pid_t zb_fork_failing(void);
static pid_t zb_raw_underscore_fork(void);
static uint64_t monotonic_ns(void);
static void *stress_worker(void *argument);
static void *bench_malloc_worker(void *argument);
static void cb_atfork_prepare(void);
static void cb_atfork_parent(void);
static void cb_atfork_child(void);
static int test_stress_concurrent_forks(unsigned fork_count);
static int test_atfork_and_failed_fork(void);
static int test_guards_and_lock_order(void);
static int test_single_thread_handler_fork(void);
static int run_benchmark(void);

#define RTLD_CALL(name) (__rtld_##name)

/* Records one lock or hook event when tracing is active. */
static void
trace_push(
	enum trace_event ev)
{
	if (trace_enabled != 0 && trace_len < TRACE_CAP)
		trace_buf[trace_len++] = ev;
}

/* Acquires a 32-bit internal lock word using Linux futex. */
static void
word_lock(
	volatile uint32_t *word)
{
	uint32_t expected;

	if (trace_enabled != 0) {
		if (word == &atfork_lock)
			trace_push(EV_LOCK_ATFORK);
		else if (word == &system_lock)
			trace_push(EV_LOCK_SYSTEM);
		else if (word == &environment_lock)
			trace_push(EV_LOCK_ENV);
		else if (word == &heap_lock)
			trace_push(EV_LOCK_HEAP);
	}

	expected = 0;
	if (__atomic_compare_exchange_n(word, &expected, 1U, 0,
					__ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;

	while (__atomic_exchange_n(word, 2U, __ATOMIC_ACQUIRE) != 0U)
		(void)syscall(SYS_futex, (uint32_t *)word, FUTEX_WAIT_PRIVATE, 2U, NULL, NULL, 0);
}

/* Releases a 32-bit internal lock word using Linux futex. */
static void
word_unlock(
	volatile uint32_t *word)
{
	if (trace_enabled != 0) {
		if (word == &atfork_lock)
			trace_push(EV_UNLOCK_ATFORK);
		else if (word == &system_lock)
			trace_push(EV_UNLOCK_SYSTEM);
		else if (word == &environment_lock)
			trace_push(EV_UNLOCK_ENV);
		else if (word == &heap_lock)
			trace_push(EV_UNLOCK_HEAP);
	}

	if (__atomic_exchange_n(word, 0U, __ATOMIC_RELEASE) == 2U)
		(void)syscall(SYS_futex, (uint32_t *)word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
}

/* No-op main attachment stub for host test. */
static void
ensure_main(
	void)
{
}

/* Returns the single stub TCB for __pthread_fork_child. */
static struct pthread_tcb *
self_tcb(
	void)
{
	return &main_tcb;
}

/* Stub syscall dispatcher for KERN_SYS_thread_self inside __pthread_fork_child. */
static intptr_t
call(
	uint32_t number,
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
		return (intptr_t)getpid();

	return 0;
}

/* Stub loader fork hooks recording order and checking child lock reset. */
static void
__rtld_fork_prepare(
	void)
{
	trace_push(EV_RTLD_PREPARE);
}

static void
__rtld_fork_parent(
	void)
{
	trace_push(EV_RTLD_PARENT);
}

static void
__rtld_fork_child(
	void)
{
	if (heap_lock == 0U && environment_lock == 0U)
		child_locks_zero_before_rtld = 1;
	trace_push(EV_RTLD_CHILD);
}

/* Stub atomic-runtime fork hooks recording order. */
static void
__libc_atomic_fork_prepare(
	void)
{
	trace_push(EV_ATOMIC_PREPARE);
}

static void
__libc_atomic_fork_parent(
	void)
{
	trace_push(EV_ATOMIC_PARENT);
}

static void
__libc_atomic_fork_child(
	void)
{
	trace_push(EV_ATOMIC_CHILD);
}

/* Stub system() child hook verifying heap/env locks are already zeroed. */
static void
test_system_fork_child(
	void)
{
	if (heap_lock == 0U && environment_lock == 0U)
		child_locks_zero_before_system = 1;
	trace_push(EV_SYSTEM_CHILD);
}

/* Stub stdio child hook. */
void
__stdio_fork_child(
	void)
{
	trace_push(EV_STDIO_CHILD);
}

#include FORK_PREPARE_BODY
#include FORK_PARENT_BODY
#include FORK_CHILD_BODY

/* Grows the mmap-backed arena used by test_heap. */
static size_t
test_heap_grow(
	void *context,
	void *end,
	size_t minimum_size)
{
	size_t page_size;
	size_t aligned;

	(void)context;
	(void)end;
	page_size = (size_t)sysconf(_SC_PAGESIZE);
	aligned = (minimum_size + page_size - 1U) & ~(page_size - 1U);
	if (test_heap_arena_used + aligned > test_heap_arena_size)
		return 0;

	test_heap_arena_used += aligned;
	return aligned;
}

static size_t
test_heap_map(
	void *context,
	size_t minimum,
	void **start)
{
	size_t page_size;
	size_t aligned;
	void *p;

	(void)context;
	page_size = (size_t)sysconf(_SC_PAGESIZE);
	aligned = (minimum + page_size - 1U) & ~(page_size - 1U);
	p = mmap(NULL, aligned, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED)
		return 0;
	*start = p;
	return aligned;
}

static size_t
test_heap_map_at(
	void *context,
	void *address,
	size_t minimum)
{
	(void)context;
	(void)address;
	(void)minimum;
	return 0;
}

static int
test_heap_unmap(
	void *context,
	void *address,
	size_t size)
{
	(void)context;
	return munmap(address, size);
}

static size_t
test_heap_shrink(
	void *context,
	void *end,
	size_t amount)
{
	(void)context;
	(void)end;
	(void)amount;
	return 0;
}

/* Initializes the real zedBSD heap allocator on a private mmap arena. */
static void
init_test_heap(
	void)
{
	size_t initial;

	test_heap_arena_size = 64U * 1024U * 1024U;
	initial = 1024U * 1024U;
	test_heap_arena = (uint8_t *)mmap(NULL, test_heap_arena_size,
					  PROT_READ | PROT_WRITE,
					  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (test_heap_arena == MAP_FAILED) {
		perror("mmap");
		exit(2);
	}

	test_heap_arena_used = initial;
	heap_allocator_init(&test_heap, test_heap_arena, initial);
	heap_allocator_set_grow(&test_heap, test_heap_grow, NULL);

	memset(&test_heap_ops, 0, sizeof(test_heap_ops));
	test_heap_ops.map = test_heap_map;
	test_heap_ops.map_at = test_heap_map_at;
	test_heap_ops.unmap = test_heap_unmap;
	test_heap_ops.shrink = test_heap_shrink;
	test_heap_ops.page_size = (size_t)sysconf(_SC_PAGESIZE);
	test_heap_ops.map_threshold = 256U * 1024U;
	test_heap_ops.segment_size = 1024U * 1024U;
	test_heap_ops.trim_threshold = 1024U * 1024U;
	test_heap_ops.trim_keep = 256U * 1024U;
	test_heap_ops.map_zeroed = 1;
	heap_allocator_set_memory_ops(&test_heap, &test_heap_ops);
}

/* Allocates from test_heap under heap_lock (matching libc malloc). */
static void *
zb_malloc(
	size_t size)
{
	void *ptr;

	word_lock(&heap_lock);
	ptr = heap_allocator_alloc(&test_heap, size);
	word_unlock(&heap_lock);
	return ptr;
}

/* Frees to test_heap under heap_lock (matching libc free). */
static void
zb_free(
	void *ptr)
{
	if (ptr == NULL)
		return;
	word_lock(&heap_lock);
	heap_allocator_free(&test_heap, ptr);
	word_unlock(&heap_lock);
}

/* Updates an environment slot under environment_lock (nested heap_lock inside). */
static int
zb_setenv(
	unsigned slot,
	const char *val)
{
	size_t len;
	char *copy;
	char *old;

	len = strlen(val) + 1U;
	word_lock(&environment_lock);
	copy = (char *)zb_malloc(len);
	if (copy == NULL) {
		word_unlock(&environment_lock);
		return -1;
	}
	memcpy(copy, val, len);
	old = env_slots[slot % TEST_ENV_SLOTS];
	env_slots[slot % TEST_ENV_SLOTS] = copy;
	if (old != NULL)
		zb_free(old);
	word_unlock(&environment_lock);
	return 0;
}

/* Reads an environment slot under environment_lock. */
static int
zb_getenv_check(
	unsigned slot)
{
	const char *s;
	int ok;

	word_lock(&environment_lock);
	s = env_slots[slot % TEST_ENV_SLOTS];
	ok = (s == NULL || s[0] == 'V');
	word_unlock(&environment_lock);
	return ok;
}

/* Performs a fork wrapped with the exact src/libc/posix.c fork() lock protocol. */
static pid_t
zb_fork(
	void)
{
	pid_t pid;

	__pthread_fork_prepare();
	__libc_atomic_fork_prepare();

	pid = (pid_t)syscall(SYS_fork);

	if (pid == 0) {
		__libc_atomic_fork_child();
		__pthread_fork_child();
	} else {
		__libc_atomic_fork_parent();
		__pthread_fork_parent();
	}

	return pid;
}

/* Simulates a failed fork() returning -1/EAGAIN through the parent unwind path. */
static pid_t
zb_fork_failing(
	void)
{
	__pthread_fork_prepare();
	__libc_atomic_fork_prepare();
	__libc_atomic_fork_parent();
	__pthread_fork_parent();
	errno = EAGAIN;
	return -1;
}

/* Simulates _Fork(): calls SYS_fork directly without touching pthread fork locks. */
static pid_t
zb_raw_underscore_fork(
	void)
{
	return (pid_t)syscall(SYS_fork);
}

/* Returns monotonic clock time in nanoseconds. */
static uint64_t
monotonic_ns(
	void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Worker thread churning small/large malloc/free and setenv concurrently with fork(). */
static void *
stress_worker(
	void *argument)
{
	unsigned id;
	unsigned iter;
	void *ring[16];
	char buf[32];

	id = (unsigned)(uintptr_t)argument;
	memset(ring, 0, sizeof(ring));
	iter = 0;

	while (__atomic_load_n(&workers_stop, __ATOMIC_ACQUIRE) == 0) {
		unsigned slot;
		size_t sz;

		slot = iter & 15U;
		if (ring[slot] != NULL) {
			zb_free(ring[slot]);
			ring[slot] = NULL;
		}

		/* Mixes small heap blocks and large mmap-backed blocks. */
		if ((iter & 31U) == 0)
			sz = 300U * 1024U;
		else
			sz = 32U + ((iter * 37U) & 1023U);

		ring[slot] = zb_malloc(sz);
		if (ring[slot] != NULL)
			memset(ring[slot], 0x5a, sz < 128U ? sz : 128U);

		snprintf(buf, sizeof(buf), "V%u_%u", id, iter);
		(void)zb_setenv((id * 16U) + (iter & 15U), buf);
		iter++;
	}

	for (iter = 0; iter < 16U; iter++) {
		if (ring[iter] != NULL)
			zb_free(ring[iter]);
	}

	return NULL;
}

/* Worker thread measuring malloc/free latency during 512 MiB heap forks. */
static void *
bench_malloc_worker(
	void *argument)
{
	(void)argument;

	while (__atomic_load_n(&workers_stop, __ATOMIC_ACQUIRE) == 0) {
		uint64_t t0;
		uint64_t dt;
		void *p;

		t0 = monotonic_ns();
		p = zb_malloc(64U);
		zb_free(p);
		dt = monotonic_ns() - t0;

		if (dt > bench_wait_max_ns)
			bench_wait_max_ns = dt;
		bench_wait_sum_ns += dt;
		bench_wait_ops++;
		if (dt > 100000ULL)
			bench_wait_over_100us++;
	}

	return NULL;
}

/* User atfork callbacks verifying malloc and getenv do not deadlock in any of the 3 hooks. */
static void
cb_atfork_prepare(
	void)
{
	void *p;

	trace_push(EV_USER_PREPARE);
	p = zb_malloc(48U);
	if (p != NULL)
		zb_free(p);
	(void)zb_setenv(0U, "V_prep");
	atfork_cb_ran_prepare = 1;
}

static void
cb_atfork_parent(
	void)
{
	void *p;

	trace_push(EV_USER_PARENT);
	p = zb_malloc(48U);
	if (p != NULL)
		zb_free(p);
	(void)zb_getenv_check(0U);
	atfork_cb_ran_parent = 1;
}

static void
cb_atfork_child(
	void)
{
	void *p;

	if (heap_lock == 0U && environment_lock == 0U)
		child_locks_zero_before_user = 1;
	trace_push(EV_USER_CHILD);

	/* A lock left held ends the child here instead of stopping the test. */
	(void)alarm(5U);
	p = zb_malloc(48U);
	if (p != NULL)
		zb_free(p);
	(void)zb_getenv_check(0U);
	atfork_cb_ran_child = 1;
}

/* Test 1: 2 threads churning small/large malloc/free + setenv across fork_count forks. */
static int
test_stress_concurrent_forks(
	unsigned fork_count)
{
	pthread_t t1;
	pthread_t t2;
	unsigned i;
	unsigned failures;
	unsigned crashed;
	unsigned invalid;
	unsigned hung;

	__atomic_store_n(&workers_stop, 0, __ATOMIC_RELEASE);
	if (pthread_create(&t1, NULL, stress_worker, (void *)(uintptr_t)0) != 0 ||
	    pthread_create(&t2, NULL, stress_worker, (void *)(uintptr_t)1) != 0) {
		fprintf(stderr, "FAIL stress: pthread_create failed\n");
		return 1;
	}

	failures = 0;
	crashed = 0;
	invalid = 0;
	hung = 0;

	for (i = 0; i < fork_count; i++) {
		pid_t pid;
		int status;
		int waited;

		pid = zb_fork();
		if (pid < 0) {
			failures++;
			continue;
		}

		if (pid == 0) {
			void *small;
			void *large;

			/* Validates heap structure, allocates small+large blocks, and checks env. */
			if (!heap_allocator_validate(&test_heap))
				_exit(11);

			small = zb_malloc(96U);
			large = zb_malloc(300U * 1024U);
			if (small == NULL || large == NULL)
				_exit(12);
			memset(small, 0xaa, 96U);
			memset(large, 0xbb, 4096U);
			zb_free(small);
			zb_free(large);

			if (!zb_getenv_check(i & 31U))
				_exit(13);
			if (zb_setenv(i & 31U, "V_child") != 0)
				_exit(14);
			if (!heap_allocator_validate(&test_heap))
				_exit(15);

			_exit(0);
		}

		/* Waits with a bounded timeout so a deadlocked child is counted and killed. */
		waited = 0;
		for (int spin = 0; spin < 200; spin++) {
			pid_t r = waitpid(pid, &status, WNOHANG);
			if (r == pid) {
				waited = 1;
				break;
			}
			if (spin > 50) {
				struct timespec ts = { 0, 1000000L };
				(void)nanosleep(&ts, NULL);
			} else {
				sched_yield();
			}
		}

		if (!waited) {
			hung++;
			failures++;
			(void)kill(pid, SIGKILL);
			(void)waitpid(pid, &status, 0);

			/* A few are proof enough: each costs the whole wait. */
			if (hung >= 5U)
				break;
		} else if (WIFSIGNALED(status)) {
			crashed++;
			failures++;
		} else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			invalid++;
			failures++;
		}
	}

	__atomic_store_n(&workers_stop, 1, __ATOMIC_RELEASE);
	(void)pthread_join(t1, NULL);
	(void)pthread_join(t2, NULL);

	printf("STRESS forks=%u failures=%u (invalid=%u crashed=%u hung=%u)\n",
	       fork_count, failures, invalid, crashed, hung);
	if (failures != 0) {
		fprintf(stderr, "FAIL stress: %u/%u children failed\n", failures, fork_count);
		return 1;
	}

	return 0;
}

/* Test 2: atfork prepare/parent/child malloc+getenv do not deadlock; failed fork releases locks. */
static int
test_atfork_and_failed_fork(
	void)
{
	pid_t pid;
	int status;
	void *p;

	atfork_count = 1U;
	atfork_handlers[0].prepare = cb_atfork_prepare;
	atfork_handlers[0].parent = cb_atfork_parent;
	atfork_handlers[0].child = cb_atfork_child;
	__libc_system_fork_child = test_system_fork_child;

	atfork_cb_ran_prepare = 0;
	atfork_cb_ran_parent = 0;
	atfork_cb_ran_child = 0;

	pid = zb_fork();
	if (pid < 0) {
		fprintf(stderr, "FAIL atfork: fork failed\n");
		return 1;
	}

	if (pid == 0) {
		if (!atfork_cb_ran_child || !child_locks_zero_before_rtld ||
		    !child_locks_zero_before_system || !child_locks_zero_before_user)
			_exit(21);
		_exit(0);
	}

	(void)waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
	    !atfork_cb_ran_prepare || !atfork_cb_ran_parent) {
		fprintf(stderr, "FAIL atfork: status=%d prep=%d par=%d\n",
			status, atfork_cb_ran_prepare, atfork_cb_ran_parent);
		return 1;
	}

	/* Exercises failed fork() path and verifies locks are released afterward. */
	if (zb_fork_failing() != -1 || errno != EAGAIN) {
		fprintf(stderr, "FAIL failed_fork: unexpected return\n");
		return 1;
	}

	if (heap_lock != 0U || environment_lock != 0U || system_lock != 0U || atfork_lock != 0U) {
		fprintf(stderr, "FAIL failed_fork: lock left held (heap=%u env=%u sys=%u atfork=%u)\n",
			heap_lock, environment_lock, system_lock, atfork_lock);
		return 1;
	}

	p = zb_malloc(64U);
	if (p == NULL) {
		fprintf(stderr, "FAIL failed_fork: malloc failed after failed fork\n");
		return 1;
	}
	zb_free(p);
	(void)zb_setenv(1U, "V_after_fail");

	atfork_count = 0U;
	return 0;
}

/* Negative / non-target guards: exact lock order, _Fork bypass, and child reset order. */
static int
test_guards_and_lock_order(
	void)
{
	pid_t pid;
	int status;
	static const enum trace_event expected_parent[] = {
		EV_LOCK_ATFORK,
		EV_USER_PREPARE,
		EV_RTLD_PREPARE,
		EV_LOCK_SYSTEM,
		EV_LOCK_ENV,
		EV_LOCK_HEAP,
		EV_ATOMIC_PREPARE,
		EV_ATOMIC_PARENT,
		EV_UNLOCK_HEAP,
		EV_UNLOCK_ENV,
		EV_UNLOCK_SYSTEM,
		EV_RTLD_PARENT,
		EV_USER_PARENT,
		EV_UNLOCK_ATFORK
	};
	unsigned i;

	/* Guard 1 (negative/non-target): _Fork() must NOT touch any fork locks. */
	trace_len = 0;
	trace_enabled = 1;
	pid = zb_raw_underscore_fork();
	if (pid == 0)
		_exit(0);
	(void)waitpid(pid, &status, 0);
	trace_enabled = 0;
	if (trace_len != 0U) {
		fprintf(stderr, "FAIL guard1: _Fork touched %u lock/hook events\n", trace_len);
		return 1;
	}

	/* Guard 2: exact lock acquisition & release order (atfork -> rtld -> system -> env -> heap -> atomic). */
	atfork_count = 1U;
	atfork_handlers[0].prepare = cb_atfork_prepare;
	atfork_handlers[0].parent = cb_atfork_parent;
	atfork_handlers[0].child = cb_atfork_child;
	__libc_system_fork_child = test_system_fork_child;

	trace_len = 0;
	trace_enabled = 1;
	/* Note: cb_atfork_prepare/parent call zb_malloc/zb_setenv; disable trace inside them by checking key events. */
	atfork_handlers[0].prepare = NULL;
	atfork_handlers[0].parent = NULL;
	atfork_handlers[0].child = NULL;

	/* Re-run with pure trace-only callbacks so expected_parent matches 1-to-1. */
	trace_len = 0;
	(void)zb_fork_failing();
	trace_enabled = 0;

	/* Checks exact sequence without user callbacks (12 events). */
	if (trace_len != 12U) {
		fprintf(stderr, "FAIL guard2: expected 12 trace events, got %u\n", trace_len);
		return 1;
	}

	/* Expected without user callbacks: skip EV_USER_PREPARE and EV_USER_PARENT. */
	{
		unsigned ei = 0;
		for (i = 0; i < sizeof(expected_parent) / sizeof(expected_parent[0]); i++) {
			if (expected_parent[i] == EV_USER_PREPARE ||
			    expected_parent[i] == EV_USER_PARENT)
				continue;
			if (trace_buf[ei] != expected_parent[i]) {
				fprintf(stderr, "FAIL guard2: event[%u]=%d expected %d\n",
					ei, (int)trace_buf[ei], (int)expected_parent[i]);
				return 1;
			}
			ei++;
		}
	}

	/* Guard 3 (negative): child resets heap_lock & environment_lock BEFORE rtld/system/user child hooks. */
	child_locks_zero_before_rtld = 0;
	child_locks_zero_before_system = 0;
	child_locks_zero_before_user = 0;
	atfork_handlers[0].child = cb_atfork_child;

	pid = zb_fork();
	if (pid == 0) {
		if (!child_locks_zero_before_rtld ||
		    !child_locks_zero_before_system ||
		    !child_locks_zero_before_user)
			_exit(31);
		_exit(0);
	}
	(void)waitpid(pid, &status, 0);
	atfork_count = 0U;

	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "FAIL guard3: child lock reset order failed (status=%d)\n", status);
		return 1;
	}

	return 0;
}

/*
 * A process that never created a thread forks while it holds both locks, as a
 * signal handler that interrupted malloc() under setenv() does.  The fork must
 * not wait for them, the parent must leave them held and the child must find
 * them free.
 */
static int
test_single_thread_handler_fork(
	void)
{
	pid_t pid;
	int status;
	int failures;

	failures = 0;
	atfork_count = 0;
	threads_created = 0;
	environment_lock = 1U;
	heap_lock = 1U;

	/* A fork that waits for its own lock ends the test here. */
	(void)alarm(10U);
	pid = zb_fork();
	if (pid == 0)
		_exit(heap_lock == 0U && environment_lock == 0U && system_lock == 0U ? 0 : 1);
	(void)alarm(0U);
	(void)waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "FAIL single: child found a lock held (status=%d)\n", status);
		failures = 1;
	}

	/* A failed fork leaves them as they were too. */
	(void)zb_fork_failing();
	if (heap_lock != 1U || environment_lock != 1U || system_lock != 0U || atfork_lock != 0U) {
		fprintf(stderr, "FAIL single: parent changed the locks (heap=%u env=%u sys=%u atfork=%u)\n",
			heap_lock, environment_lock, system_lock, atfork_lock);
		failures = 1;
	}

	environment_lock = 0;
	heap_lock = 0;
	threads_created = 1U;
	return failures;
}

/* Test 3: single-thread fork latency + other thread malloc wait during 512 MiB heap fork. */
static int
run_benchmark(
	void)
{
	uint64_t t0;
	uint64_t t1;
	unsigned i;
	size_t big_size;
	uint8_t *big_heap;
	size_t page_size;
	pthread_t worker;

	/* 3a: Single-thread fork() time (1,000 forks). */
	t0 = monotonic_ns();
	for (i = 0; i < 1000U; i++) {
		pid_t pid = zb_fork();
		int status;
		if (pid == 0)
			_exit(0);
		(void)waitpid(pid, &status, 0);
	}
	t1 = monotonic_ns();
	printf("BENCH single-thread fork: %.1f us/fork (1000 forks)\n",
	       (double)(t1 - t0) / 1000.0 / 1000.0);

	/* 3b: 512 MiB resident heap + other thread malloc wait time during 20 forks. */
	big_size = 512U * 1024U * 1024U;
	page_size = (size_t)sysconf(_SC_PAGESIZE);
	big_heap = (uint8_t *)mmap(NULL, big_size, PROT_READ | PROT_WRITE,
				   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (big_heap == MAP_FAILED) {
		perror("mmap 512MiB");
		return 1;
	}

	/* Faults in all 512 MiB of pages so fork() copies the full page tables. */
	for (size_t off = 0; off < big_size; off += page_size)
		big_heap[off] = (uint8_t)(off >> 12);

	__atomic_store_n(&workers_stop, 0, __ATOMIC_RELEASE);
	bench_wait_max_ns = 0;
	bench_wait_sum_ns = 0;
	bench_wait_ops = 0;
	bench_wait_over_100us = 0;

	if (pthread_create(&worker, NULL, bench_malloc_worker, NULL) != 0) {
		(void)munmap(big_heap, big_size);
		return 1;
	}

	t0 = monotonic_ns();
	for (i = 0; i < 20U; i++) {
		pid_t pid = zb_fork();
		int status;
		if (pid == 0)
			_exit(0);
		(void)waitpid(pid, &status, 0);
	}
	t1 = monotonic_ns();

	__atomic_store_n(&workers_stop, 1, __ATOMIC_RELEASE);
	(void)pthread_join(worker, NULL);
	(void)munmap(big_heap, big_size);

	printf("BENCH 512MiB fork: avg_fork=%.2f ms, other_thread_malloc_max=%.3f ms, avg=%.1f ns, >100us_waits=%llu (ops=%llu)\n",
	       (double)(t1 - t0) / 20.0 / 1000000.0,
	       (double)bench_wait_max_ns / 1000000.0,
	       bench_wait_ops ? (double)bench_wait_sum_ns / (double)bench_wait_ops : 0.0,
	       (unsigned long long)bench_wait_over_100us,
	       (unsigned long long)bench_wait_ops);

	return 0;
}

/*
 * Runs all fork heap/environment lock host tests or the benchmark when given --bench.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned forks;
	int failures;

	init_test_heap();

	if (argc > 1 && strcmp(argv[1], "--bench") == 0)
		return run_benchmark();

	forks = 20000U;
	if (argc > 1 && strcmp(argv[1], "--fast") == 0)
		forks = 500U;

	failures = 0;
	failures += test_guards_and_lock_order();
	failures += test_atfork_and_failed_fork();
	failures += test_single_thread_handler_fork();
	failures += test_stress_concurrent_forks(forks);

	if (failures != 0) {
		printf("fork-heap-env-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	printf("fork-heap-env-host-test: PASS\n");
	return 0;
}
