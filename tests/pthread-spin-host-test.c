/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for process-shared and process-private pthread spinlocks.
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
 * Isolates the tested spinlock symbols from the host C library's pthread
 * symbols so the host test can still use host pthreads for worker threads.
 */
typedef volatile uint32_t zb_spinlock_t;

#define pthread_spinlock_t zb_spinlock_t
#define pthread_spin_init zb_spin_init
#define pthread_spin_destroy zb_spin_destroy
#define pthread_spin_trylock zb_spin_trylock
#define pthread_spin_lock zb_spin_lock
#define pthread_spin_unlock zb_spin_unlock

/*
 * Shared test state for observing release-before-read ordering in unlock.
 * When active, releasing the lock word immediately invalidates the page or
 * clears the word so any post-release read of the lock is caught.
 */
static volatile zb_spinlock_t *trap_lock_address;
static void *trap_page_address;
static size_t trap_page_size;
static int trap_zero_on_release;
static int trap_protect_on_release;
static int last_wake_pshared;
static unsigned wake_count;
static uint32_t last_wait_value;
static int last_wait_pshared;
static unsigned wait_count;

/*
 * Context passed to each worker thread in the private contention test.
 */
struct private_worker_ctx {
	zb_spinlock_t *lock;
	unsigned *counter;
	unsigned iterations;
};

/*
 * Layout of the shared mapping used by the cross-process wait/wake test.
 */
struct shared_test_region {
	zb_spinlock_t lock;
	volatile uint32_t child_entered;
	volatile uint32_t child_acquired;
	volatile uint32_t child_done;
};

/* Forward declarations. */
static uint32_t real_atomic_fetch_and(volatile uint32_t *ptr, uint32_t mask, int order);
static uint32_t real_atomic_store_n(volatile uint32_t *ptr, uint32_t val, int order);
static uint32_t trap_atomic_fetch_and(volatile uint32_t *ptr, uint32_t mask, int order);
static void trap_atomic_store_n(volatile uint32_t *ptr, uint32_t val, int order);
static int usync_wait_word_flags(volatile uint32_t *address, uint32_t value, const struct timespec *timeout, int pshared);
static int usync_wait_word(volatile uint32_t *address, uint32_t value, const struct timespec *timeout);
static void usync_wake_word_flags(volatile uint32_t *address, unsigned count, int pshared);
static void usync_wake_word(volatile uint32_t *address, unsigned count);
static void *private_worker(void *argument);
static int test_shared_cross_process(void);
static int test_private_contention(void);
static int test_static_zero_init(void);
static int test_error_and_bit_preservation(void);
static int test_unlock_reads_before_release(void);
static void *shared_wait_worker(void *argument);
static int test_wait_passes_observed_word(void);

/* Executes the real atomic fetch-and before macro interception. */
static uint32_t
real_atomic_fetch_and(
	volatile uint32_t *ptr,
	uint32_t mask,
	int order)
{
	uint32_t previous;

	/* Performs the atomic bit-clear on the lock word. */
	previous = __atomic_fetch_and(ptr, mask, order);

	/* Reports the previous word value. */
	return previous;
}

/* Executes the real atomic store before macro interception. */
static uint32_t
real_atomic_store_n(
	volatile uint32_t *ptr,
	uint32_t val,
	int order)
{
	/* Performs the atomic store on the lock word. */
	__atomic_store_n(ptr, val, order);

	/* Succeeded. */
	return 0;
}

/* Intercepts atomic fetch-and to simulate immediate reuse or unmap after release. */
static uint32_t
trap_atomic_fetch_and(
	volatile uint32_t *ptr,
	uint32_t mask,
	int order)
{
	uint32_t previous;

	/* Releases the lock word first. */
	previous = real_atomic_fetch_and(ptr, mask, order);

	/* Simulates another process clearing or unmapping the released lock. */
	if (ptr == trap_lock_address) {
		if (trap_zero_on_release != 0)
			real_atomic_store_n(ptr, 0, __ATOMIC_RELAXED);
		if (trap_protect_on_release != 0 && trap_page_address != NULL)
			(void)mprotect(trap_page_address, trap_page_size, PROT_NONE);
	}

	/* Reports the word value observed before the release. */
	return previous;
}

/* Intercepts atomic store to simulate immediate reuse or unmap after release. */
static void
trap_atomic_store_n(
	volatile uint32_t *ptr,
	uint32_t val,
	int order)
{
	/* Releases the lock word first. */
	(void)real_atomic_store_n(ptr, val, order);

	/* Simulates another process clearing or unmapping the released lock. */
	if (ptr == trap_lock_address) {
		if (trap_zero_on_release != 0)
			(void)real_atomic_store_n(ptr, 0, __ATOMIC_RELAXED);
		if (trap_protect_on_release != 0 && trap_page_address != NULL)
			(void)mprotect(trap_page_address, trap_page_size, PROT_NONE);
	}
}

/* Waits on a 32-bit word using Linux futex with private or shared key. */
static int
usync_wait_word_flags(
	volatile uint32_t *address,
	uint32_t value,
	const struct timespec *timeout,
	int pshared)
{
	int op;
	long result;

	/* Records the wait expected value and scope for waiter checks. */
	__atomic_store_n(&last_wait_value, value, __ATOMIC_RELAXED);
	__atomic_store_n(&last_wait_pshared, pshared, __ATOMIC_RELAXED);
	(void)__atomic_fetch_add(&wait_count, 1U, __ATOMIC_RELAXED);

	/* Selects private or process-shared futex wait. */
	op = FUTEX_WAIT_PRIVATE;
	if (pshared != 0)
		op = FUTEX_WAIT;

	/* Blocks until woken or the word differs from the expected value. */
	result = syscall(SYS_futex, (uint32_t *)address, op, value, timeout, NULL, 0);
	if (result < 0)
		return errno;

	/* Succeeded: wait completed. */
	return 0;
}

/* Waits on a private 32-bit word. */
static int
usync_wait_word(
	volatile uint32_t *address,
	uint32_t value,
	const struct timespec *timeout)
{
	int error;

	/* Forwards to the flagged wait with private scope. */
	error = usync_wait_word_flags(address, value, timeout, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Wakes sleepers on a 32-bit word using Linux futex with private or shared key. */
static void
usync_wake_word_flags(
	volatile uint32_t *address,
	unsigned count,
	int pshared)
{
	int op;

	/* Records the wake scope for ordering checks. */
	last_wake_pshared = pshared;
	wake_count++;

	/* Selects private or process-shared futex wake. */
	op = FUTEX_WAKE_PRIVATE;
	if (pshared != 0)
		op = FUTEX_WAKE;

	/* Wakes up to count waiters without touching user memory if unmapped. */
	(void)syscall(SYS_futex, (uint32_t *)address, op, (int)count, NULL, NULL, 0);
}

/* Wakes sleepers on a private 32-bit word. */
static void
usync_wake_word(
	volatile uint32_t *address,
	unsigned count)
{
	/* Forwards to the flagged wake with private scope. */
	usync_wake_word_flags(address, count, 0);
}

#ifdef SPIN_DEFINES_BODY
#include SPIN_DEFINES_BODY
#endif

#define __atomic_fetch_and(ptr, mask, order) trap_atomic_fetch_and((ptr), (mask), (order))
#define __atomic_store_n(ptr, val, order) trap_atomic_store_n((ptr), (val), (order))

#include SPIN_INIT_BODY
#include SPIN_DESTROY_BODY
#include SPIN_TRYLOCK_BODY
#include SPIN_LOCK_BODY
#include SPIN_UNLOCK_BODY

#undef __atomic_fetch_and
#undef __atomic_store_n

/* Increments a shared counter under a private spinlock. */
static void *
private_worker(
	void *argument)
{
	struct private_worker_ctx *ctx;
	unsigned i;
	int error;

	ctx = (struct private_worker_ctx *)argument;

	/* Acquires and releases the spinlock for every increment. */
	for (i = 0; i < ctx->iterations; i++) {
		error = zb_spin_lock(ctx->lock);
		if (error != 0)
			return (void *)(intptr_t)error;

		(*ctx->counter)++;

		error = zb_spin_unlock(ctx->lock);
		if (error != 0)
			return (void *)(intptr_t)error;
	}

	/* Succeeded: all increments completed. */
	return NULL;
}

/* Verifies that a process-shared spinlock wakes a waiter in another process. */
static int
test_shared_cross_process(
	void)
{
	struct shared_test_region *region;
	pid_t pid;
	int error;
	int status;
	int elapsed_ms;
	struct timespec delay;

	/* Maps a shared page visible to both parent and child. */
	region = (struct shared_test_region *)mmap(NULL,
						   sizeof(*region),
						   PROT_READ | PROT_WRITE,
						   MAP_SHARED | MAP_ANONYMOUS,
						   -1,
						   0);
	if (region == MAP_FAILED) {
		fprintf(stderr, "FAIL shared: mmap failed\n");
		return 1;
	}

	memset(region, 0, sizeof(*region));

	/* Initializes and locks the shared spinlock in the parent. */
	error = zb_spin_init(&region->lock, PTHREAD_PROCESS_SHARED);
	if (error != 0) {
		fprintf(stderr, "FAIL shared: init returned %d\n", error);
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	error = zb_spin_lock(&region->lock);
	if (error != 0) {
		fprintf(stderr, "FAIL shared: parent lock returned %d\n", error);
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	/* Forks a child that blocks on the shared spinlock. */
	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "FAIL shared: fork failed\n");
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	if (pid == 0) {
		__atomic_store_n(&region->child_entered, 1U, __ATOMIC_RELEASE);
		error = zb_spin_lock(&region->lock);
		if (error != 0)
			_exit(10);

		__atomic_store_n(&region->child_acquired, 1U, __ATOMIC_RELEASE);
		error = zb_spin_unlock(&region->lock);
		if (error != 0)
			_exit(11);

		__atomic_store_n(&region->child_done, 1U, __ATOMIC_RELEASE);
		_exit(0);
	}

	/* Waits until the child has started and had time to sleep in futex. */
	delay.tv_sec = 0;
	delay.tv_nsec = 10 * 1000 * 1000L;
	while (__atomic_load_n(&region->child_entered, __ATOMIC_ACQUIRE) == 0)
		(void)nanosleep(&delay, NULL);

	delay.tv_sec = 0;
	delay.tv_nsec = 50 * 1000 * 1000L;
	(void)nanosleep(&delay, NULL);

	/* Releases the spinlock so the sleeping child must wake up. */
	error = zb_spin_unlock(&region->lock);
	if (error != 0) {
		fprintf(stderr, "FAIL shared: parent unlock returned %d\n", error);
		(void)kill(pid, SIGKILL);
		(void)waitpid(pid, &status, 0);
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	/* Waits up to 2 seconds for the child to acquire, release, and exit. */
	delay.tv_sec = 0;
	delay.tv_nsec = 10 * 1000 * 1000L;
	elapsed_ms = 0;
	while (elapsed_ms < 2000) {
		if (waitpid(pid, &status, WNOHANG) == pid)
			break;

		(void)nanosleep(&delay, NULL);
		elapsed_ms += 10;
	}

	/* Fails if the child timed out waiting to be woken. */
	if (elapsed_ms >= 2000) {
		fprintf(stderr, "FAIL shared: child timed out waiting for wake\n");
		(void)kill(pid, SIGKILL);
		(void)waitpid(pid, &status, 0);
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	/* Verifies the child exited cleanly after acquiring the lock. */
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
	    __atomic_load_n(&region->child_acquired, __ATOMIC_ACQUIRE) == 0 ||
	    __atomic_load_n(&region->child_done, __ATOMIC_ACQUIRE) == 0) {
		fprintf(stderr, "FAIL shared: child exited abnormally (status=%d)\n", status);
		(void)munmap(region, sizeof(*region));
		return 1;
	}

	/* Cleans up the shared lock and mapping. */
	error = zb_spin_destroy(&region->lock);
	(void)munmap(region, sizeof(*region));
	if (error != 0) {
		fprintf(stderr, "FAIL shared: destroy returned %d\n", error);
		return 1;
	}

	/* Succeeded: cross-process wait and wake worked. */
	return 0;
}

/* Verifies private spinlock mutual exclusion across two threads. */
static int
test_private_contention(
	void)
{
	zb_spinlock_t lock;
	unsigned counter;
	struct private_worker_ctx ctx;
	pthread_t t1;
	pthread_t t2;
	void *r1;
	void *r2;
	int error;

	/* Initializes the private spinlock and shared counter. */
	error = zb_spin_init(&lock, PTHREAD_PROCESS_PRIVATE);
	if (error != 0) {
		fprintf(stderr, "FAIL private: init returned %d\n", error);
		return 1;
	}

	counter = 0;
	ctx.lock = &lock;
	ctx.counter = &counter;
	ctx.iterations = 100000U;

	/* Runs two threads incrementing the counter 100,000 times each. */
	if (pthread_create(&t1, NULL, private_worker, &ctx) != 0) {
		fprintf(stderr, "FAIL private: pthread_create 1 failed\n");
		return 1;
	}

	if (pthread_create(&t2, NULL, private_worker, &ctx) != 0) {
		fprintf(stderr, "FAIL private: pthread_create 2 failed\n");
		(void)pthread_join(t1, NULL);
		return 1;
	}

	(void)pthread_join(t1, &r1);
	(void)pthread_join(t2, &r2);

	/* Verifies both threads succeeded and no increments were lost. */
	if (r1 != NULL || r2 != NULL || counter != 200000U) {
		fprintf(stderr, "FAIL private: counter=%u (expected 200000)\n", counter);
		return 1;
	}

	/* Destroys the private spinlock. */
	error = zb_spin_destroy(&lock);
	if (error != 0) {
		fprintf(stderr, "FAIL private: destroy returned %d\n", error);
		return 1;
	}

	/* Succeeded: private contention passed. */
	return 0;
}

/* Verifies that a zero-initialized static spinlock behaves as unlocked private. */
static int
test_static_zero_init(
	void)
{
	static zb_spinlock_t static_lock;
	int error;

	/* Acquires the zero-initialized lock without calling init. */
	error = zb_spin_trylock(&static_lock);
	if (error != 0) {
		fprintf(stderr, "FAIL static_zero: trylock returned %d\n", error);
		return 1;
	}

	/* Confirms a second trylock reports EBUSY. */
	error = zb_spin_trylock(&static_lock);
	if (error != EBUSY) {
		fprintf(stderr, "FAIL static_zero: second trylock returned %d\n", error);
		return 1;
	}

	/* Releases the lock and confirms it can be destroyed. */
	error = zb_spin_unlock(&static_lock);
	if (error != 0) {
		fprintf(stderr, "FAIL static_zero: unlock returned %d\n", error);
		return 1;
	}

	error = zb_spin_destroy(&static_lock);
	if (error != 0) {
		fprintf(stderr, "FAIL static_zero: destroy returned %d\n", error);
		return 1;
	}

	/* Succeeded: static zero-initialized spinlock passed. */
	return 0;
}

/* Verifies error returns and that bit 31 survives trylock and unlock. */
static int
test_error_and_bit_preservation(
	void)
{
	zb_spinlock_t lock;
	uint32_t word;
	int error;

	/* Rejects NULL and invalid pshared values. */
	if (zb_spin_init(NULL, PTHREAD_PROCESS_PRIVATE) != EINVAL) {
		fprintf(stderr, "FAIL errors: init(NULL) did not return EINVAL\n");
		return 1;
	}

	if (zb_spin_init(&lock, 12345) != EINVAL) {
		fprintf(stderr, "FAIL errors: init(invalid) did not return EINVAL\n");
		return 1;
	}

	if (zb_spin_destroy(NULL) != EINVAL) {
		fprintf(stderr, "FAIL errors: destroy(NULL) did not return EINVAL\n");
		return 1;
	}

	if (zb_spin_trylock(NULL) != EINVAL) {
		fprintf(stderr, "FAIL errors: trylock(NULL) did not return EINVAL\n");
		return 1;
	}

	if (zb_spin_lock(NULL) != EINVAL) {
		fprintf(stderr, "FAIL errors: lock(NULL) did not return EINVAL\n");
		return 1;
	}

	if (zb_spin_unlock(NULL) != EPERM) {
		fprintf(stderr, "FAIL errors: unlock(NULL) did not return EPERM\n");
		return 1;
	}

	/* Initializes a shared spinlock and checks unlocked error paths. */
	error = zb_spin_init(&lock, PTHREAD_PROCESS_SHARED);
	if (error != 0) {
		fprintf(stderr, "FAIL errors: init(SHARED) returned %d\n", error);
		return 1;
	}

	if (zb_spin_unlock(&lock) != EPERM) {
		fprintf(stderr, "FAIL errors: unlock(unlocked shared) did not return EPERM\n");
		return 1;
	}

	/* Acquires via trylock and verifies bit 31 is preserved. */
	error = zb_spin_trylock(&lock);
	if (error != 0) {
		fprintf(stderr, "FAIL errors: trylock(shared) returned %d\n", error);
		return 1;
	}

	word = __atomic_load_n(&lock, __ATOMIC_RELAXED);
	if ((word & 0x80000000U) == 0 || (word & 1U) == 0) {
		fprintf(stderr, "FAIL errors: trylock lost shared bit (word=0x%x)\n", word);
		return 1;
	}

	/* Confirms destroy reports EBUSY while held. */
	if (zb_spin_destroy(&lock) != EBUSY) {
		fprintf(stderr, "FAIL errors: destroy(locked) did not return EBUSY\n");
		return 1;
	}

	/* Confirms trylock on a held shared lock returns EBUSY and keeps bit 31. */
	if (zb_spin_trylock(&lock) != EBUSY) {
		fprintf(stderr, "FAIL errors: second trylock did not return EBUSY\n");
		return 1;
	}

	word = __atomic_load_n(&lock, __ATOMIC_RELAXED);
	if ((word & 0x80000000U) == 0) {
		fprintf(stderr, "FAIL errors: busy trylock lost shared bit (word=0x%x)\n", word);
		return 1;
	}

	/* Unlocks and confirms bit 31 stays set while bit 0 is cleared. */
	error = zb_spin_unlock(&lock);
	if (error != 0) {
		fprintf(stderr, "FAIL errors: unlock(shared) returned %d\n", error);
		return 1;
	}

	word = __atomic_load_n(&lock, __ATOMIC_RELAXED);
	if ((word & 0x80000000U) == 0 || (word & 1U) != 0) {
		fprintf(stderr, "FAIL errors: unlock left wrong word (word=0x%x)\n", word);
		return 1;
	}

	/* Confirms destroy succeeds once unlocked even with bit 31 set. */
	if (zb_spin_destroy(&lock) != 0) {
		fprintf(stderr, "FAIL errors: destroy(unlocked shared) failed\n");
		return 1;
	}

	/* Succeeded: all error paths and bit preservation checks passed. */
	return 0;
}

/* Verifies that unlock reads the shared bit before releasing the lock word. */
static int
test_unlock_reads_before_release(
	void)
{
	zb_spinlock_t lock;
	void *page;
	size_t pagesize;
	pid_t pid;
	int status;
	int error;

	/* Checks that zeroing the word right after release still wakes as shared. */
	error = zb_spin_init(&lock, PTHREAD_PROCESS_SHARED);
	if (error != 0) {
		fprintf(stderr, "FAIL unlock_order: init failed\n");
		return 1;
	}

	error = zb_spin_lock(&lock);
	if (error != 0) {
		fprintf(stderr, "FAIL unlock_order: lock failed\n");
		return 1;
	}

	trap_lock_address = &lock;
	trap_zero_on_release = 1;
	trap_protect_on_release = 0;
	last_wake_pshared = -1;
	wake_count = 0;

	error = zb_spin_unlock(&lock);

	trap_lock_address = NULL;
	trap_zero_on_release = 0;

	if (error != 0 || wake_count != 1 || last_wake_pshared == 0) {
		fprintf(stderr, "FAIL unlock_order: wake used pshared=%d (count=%u, err=%d)\n",
			last_wake_pshared, wake_count, error);
		return 1;
	}

	/* Checks in a child that protecting the page after release does not fault. */
	pagesize = (size_t)sysconf(_SC_PAGESIZE);
	page = mmap(NULL, pagesize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (page == MAP_FAILED) {
		fprintf(stderr, "FAIL unlock_order: mmap failed\n");
		return 1;
	}

	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "FAIL unlock_order: fork failed\n");
		(void)munmap(page, pagesize);
		return 1;
	}

	if (pid == 0) {
		zb_spinlock_t *page_lock;

		page_lock = (zb_spinlock_t *)page;
		if (zb_spin_init(page_lock, PTHREAD_PROCESS_SHARED) != 0)
			_exit(20);
		if (zb_spin_lock(page_lock) != 0)
			_exit(21);

		trap_lock_address = page_lock;
		trap_page_address = page;
		trap_page_size = pagesize;
		trap_zero_on_release = 0;
		trap_protect_on_release = 1;
		last_wake_pshared = -1;

		error = zb_spin_unlock(page_lock);
		if (error != 0 || last_wake_pshared == 0)
			_exit(22);

		_exit(0);
	}

	(void)waitpid(pid, &status, 0);
	(void)munmap(page, pagesize);

	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "FAIL unlock_order: child faulted or failed (status=%d)\n", status);
		return 1;
	}

	/* Succeeded: unlock did not touch the lock word after releasing it. */
	return 0;
}

/* Blocks on a shared spinlock in a helper thread so wait arguments are recorded. */
static void *
shared_wait_worker(
	void *argument)
{
	zb_spinlock_t *lock;
	int error;

	lock = (zb_spinlock_t *)argument;

	/* Acquires and immediately releases the shared spinlock. */
	error = zb_spin_lock(lock);
	if (error != 0)
		return (void *)(intptr_t)error;

	error = zb_spin_unlock(lock);
	if (error != 0)
		return (void *)(intptr_t)error;

	/* Succeeded. */
	return NULL;
}

/* Verifies that a waiter on a shared spinlock sleeps on the exact loaded word. */
static int
test_wait_passes_observed_word(
	void)
{
	zb_spinlock_t lock;
	pthread_t worker;
	void *result;
	struct timespec delay;
	int error;

	/* Initializes and holds a shared spinlock. */
	error = zb_spin_init(&lock, PTHREAD_PROCESS_SHARED);
	if (error != 0) {
		fprintf(stderr, "FAIL wait_word: init failed\n");
		return 1;
	}

	error = zb_spin_lock(&lock);
	if (error != 0) {
		fprintf(stderr, "FAIL wait_word: lock failed\n");
		return 1;
	}

	__atomic_store_n(&last_wait_value, 0U, __ATOMIC_RELAXED);
	__atomic_store_n(&last_wait_pshared, -1, __ATOMIC_RELAXED);
	__atomic_store_n(&wait_count, 0U, __ATOMIC_RELAXED);

	/* Starts a thread that must block in usync_wait_word_flags. */
	if (pthread_create(&worker, NULL, shared_wait_worker, (void *)&lock) != 0) {
		fprintf(stderr, "FAIL wait_word: pthread_create failed\n");
		return 1;
	}

	delay.tv_sec = 0;
	delay.tv_nsec = 5 * 1000 * 1000L;
	while (__atomic_load_n(&wait_count, __ATOMIC_RELAXED) == 0)
		(void)nanosleep(&delay, NULL);

	(void)nanosleep(&delay, NULL);

	/* Releases the lock and joins the waiter. */
	error = zb_spin_unlock(&lock);
	(void)pthread_join(worker, &result);
	if (error != 0 || result != NULL) {
		fprintf(stderr, "FAIL wait_word: unlock/join failed\n");
		return 1;
	}

	/* Confirms the waiter passed both bit 31 and bit 0 as the expected value. */
	if (__atomic_load_n(&last_wait_value, __ATOMIC_RELAXED) != 0x80000001U ||
	    __atomic_load_n(&last_wait_pshared, __ATOMIC_RELAXED) == 0) {
		fprintf(stderr, "FAIL wait_word: expected 0x80000001/pshared=1, got 0x%x/pshared=%d\n",
			__atomic_load_n(&last_wait_value, __ATOMIC_RELAXED),
			__atomic_load_n(&last_wait_pshared, __ATOMIC_RELAXED));
		return 1;
	}

	/* Succeeded: waiter passed exact loaded word and shared key. */
	return 0;
}

/*
 * Runs all pthread spinlock host tests.
 */
int
main(
	void)
{
	int failures;

	failures = 0;
	(void)trap_atomic_fetch_and;
	(void)trap_atomic_store_n;
	(void)usync_wait_word;
	(void)usync_wake_word;

	/* Runs each spinlock test case in order. */
	failures += test_shared_cross_process();
	failures += test_private_contention();
	failures += test_static_zero_init();
	failures += test_error_and_bit_preservation();
	failures += test_unlock_reads_before_release();
	failures += test_wait_passes_observed_word();

	/* Reports overall test failure. */
	if (failures != 0) {
		printf("pthread-spin-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: all spinlock host checks passed. */
	printf("pthread-spin-host-test: PASS\n");
	return 0;
}
