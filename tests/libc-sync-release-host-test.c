/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that libc leaves a synchronization object alone once it is released.
 *
 * As soon as an unlock has freed the word, another thread may take the object,
 * destroy it and give its memory back.  So the thread that released it may
 * still use the address, to wake a sleeper, but not the memory.
 *
 * The functions are cut out of the C library by the shell script beside this
 * file and included here.  Their atomic exchange is a stand-in that takes the
 * object's page away right after it has stored the word that frees the object,
 * so that every later access of the memory ends the case.  One
 * thread is enough, and the outcome does not depend on time.
 */

#include "src/libc/pthread-robust.h"

#include <uapi/usync.h>
#include <errno.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The number of the calling thread. */
#define SELF			7U

/* The library's names for its marks and attributes. */
#define COND_WAITERS		0x80000000U
#define RWLOCK_WAITERS		0x80000000U
#define ROBUST_DEPTH_SHIFT	8
#define SEM_MAGIC		0x5a53454dU
#define SEM_WAITERS_BIT		0x80000000U
#define SEM_COUNT_MASK		0x7fffffffU
#undef SEM_VALUE_MAX
#define SEM_VALUE_MAX		2147483647U
#undef PTHREAD_MUTEX_RECURSIVE
#undef PTHREAD_MUTEX_ROBUST
#undef PTHREAD_CANCEL_ENABLE
#define PTHREAD_MUTEX_RECURSIVE	1
#define PTHREAD_MUTEX_ROBUST	1

/* The system call the included functions make. */
#define KERN_SYS_usync		1

/*
 * The library's objects, whose members have the library's names.
 */
struct zed_mutex {
	volatile uint32_t locked;
	unsigned owner;
	unsigned count;
	unsigned type;
	unsigned pshared;
	unsigned robust;
};
struct zed_cond {
	volatile uint32_t sequence;
	unsigned pshared;
	unsigned clock;
};
struct zed_rwlock {
	volatile uint32_t guard;
	volatile uint32_t sequence;
	unsigned readers;
	unsigned writer;
	unsigned pshared;
};
struct zed_sem {
	volatile uint32_t value;
	volatile uint32_t waiters;
	volatile uint32_t guard;
	uint32_t pshared;
	uint32_t magic;
};

/* What the C library calls on its way through the included functions. */
static uint32_t test_exchange(volatile uint32_t *word, uint32_t value);
static int test_compare_exchange(volatile uint32_t *word, uint32_t *expected, uint32_t desired);
static intptr_t test_syscall(uintptr_t address, uintptr_t operation, uintptr_t value, uintptr_t timeout, uintptr_t count, uintptr_t flags);
static intptr_t syscall_result(intptr_t result);
static void test_testcancel(void);
static int test_relock(struct zed_mutex *m);
static int __pthread_cancel_enabled(void);
static int cancel_pending(void);
static void rwlock_guard_lock(struct zed_rwlock *lock);
static int usync_wait_word_flags_cancelable(volatile uint32_t *address, uint32_t value, const struct timespec *timeout, int pshared, int cancelable, unsigned timeout_flags);
static intptr_t call(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f);
int zed_robust_unlock(struct zed_mutex *m);
int zed_mutex_unlock(struct zed_mutex *m);
int zed_rwlock_unlock(struct zed_rwlock *lock);
int zed_sem_post(struct zed_sem *sem);
void zed_robust_wake(volatile uint32_t *word, unsigned count, int pshared);

/* The list of the calling thread's robust mutexes. */
static struct kern_robust_head robust_head;

/* The host's C library has names and types of its own for these. */
#define pthread_mutex_t			struct zed_mutex
#define pthread_cond_t			struct zed_cond
#define pthread_rwlock_t		struct zed_rwlock
#define sem_t				struct zed_sem
#define pthread_mutex_unlock		zed_mutex_unlock
#define pthread_mutex_lock		test_relock
#define pthread_rwlock_unlock		zed_rwlock_unlock
#define pthread_testcancel		test_testcancel
#define pthread_self()			SELF
#define sem_post			zed_sem_post
#define __pthread_robust_unlock		zed_robust_unlock
#define __pthread_robust_wake		zed_robust_wake
#define __pthread_robust_head()		(&robust_head)
#define __atomic_exchange_n(word, value, order)	test_exchange(word, value)
#define __atomic_compare_exchange_n(word, expected, desired, weak, success, failure) \
	test_compare_exchange(word, expected, desired)
#define __syscall6(number, a, b, c, d, e, f)	((void)(number), test_syscall(a, b, c, d, e, f))
#include SECTION_INC
#undef pthread_mutex_t
#undef pthread_cond_t
#undef pthread_rwlock_t
#undef sem_t
#undef __atomic_exchange_n
#undef __atomic_compare_exchange_n

/* The name of the running case, and how many of its checks have failed. */
static const char *case_name;
static int failures;

/* The page with the object of the case, and its size. */
static void *page;
static size_t page_size;

/* The word whose exchange releases the object, and whether that has happened. */
static volatile uint32_t *release_word;
static int released;

/* The condition that is woken at the release, for the case of a waiter. */
static struct zed_cond *woken_cond;

/* The wakes since the release: how many, the last one's word, count and flags. */
static int wakes;
static uintptr_t wake_address;
static uintptr_t wake_count;
static uintptr_t wake_flags;

/* How many waits the kernel has been asked for. */
static int waits;

/* What the kernel answers to each of them; the memory is gone unless a case says else. */
static int wait_answers[3] = { -EFAULT, -EFAULT, -EFAULT };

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

/* Stores a word; the one that frees the object takes its page away as well. */
static uint32_t
test_exchange(
	volatile uint32_t *word,
	uint32_t value)
{
	uint32_t old;
	int error;

	old = __atomic_exchange_n(word, value, __ATOMIC_SEQ_CST);
	if (word != release_word)
		return old;

	/* A broadcast comes before the end of the condition. */
	if (woken_cond != NULL)
		woken_cond->sequence = (woken_cond->sequence + 1U) & ~COND_WAITERS;
	error = mprotect(page, page_size, PROT_NONE);
	check(error == 0, "the page is taken away");
	released = 1;

	return old;
}

/* Compares and stores a word; the one that frees the object takes its page away as well. */
static int
test_compare_exchange(
	volatile uint32_t *word,
	uint32_t *expected,
	uint32_t desired)
{
	int swapped;
	int error;

	/* Performs the compare-and-exchange on the target word. */
	swapped = __atomic_compare_exchange_n(word,
					      expected,
					      desired,
					      0,
					      __ATOMIC_SEQ_CST,
					      __ATOMIC_SEQ_CST);

	/* Leaves the page intact unless this exchange released the object. */
	if (swapped == 0 || word != release_word)
		return swapped;

	/* Takes the object's page away right after the release store. */
	error = mprotect(page, page_size, PROT_NONE);
	check(error == 0, "the page is taken away");
	released = 1;

	/* Succeeded: reports that the compare-and-exchange stored the new word. */
	return swapped;
}

/* Stands for the kernel, which finds no memory where the object was. */
static intptr_t
test_syscall(
	uintptr_t address,
	uintptr_t operation,
	uintptr_t value,
	uintptr_t timeout,
	uintptr_t count,
	uintptr_t flags)
{
	(void)value;
	(void)timeout;
	check(released, "the kernel is asked after the release");

	/* A wait reads the word, which is gone; it must not be tried for ever. */
	if (operation == KERN_USYNC_WAIT) {
		if (waits >= 3)
			_exit(1);
		return wait_answers[waits++];
	}

	/* A shared word is found through its mapping, a private one is only a number. */
	wakes++;
	wake_address = address;
	wake_count = count;
	wake_flags = flags;
	if ((flags & KERN_USYNC_PRIVATE) == 0U)
		return -EINVAL;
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

/* No case cancels a thread. */
static void
test_testcancel(
	void)
{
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

/* The guard of a lock, taken while another thread waits for it. */
static void
rwlock_guard_lock(
	struct zed_rwlock *lock)
{
	lock->guard = 2U;
}

/* Checks a wake that came after the release. */
static void
check_wake(
	volatile uint32_t *word,
	uintptr_t count,
	uintptr_t flags)
{
	check(wake_address == (uintptr_t)word, "the word that is woken");
	check(wake_count == count, "how many are woken");
	check(wake_flags == flags, "whether the wake is private");
	check(errno == 0, "errno is left alone");
}

/* Unlocks a mutex that another thread waits for. */
static void
mutex_case(
	unsigned pshared,
	unsigned robust)
{
	struct zed_mutex *m;
	int error;

	m = page;
	m->locked = robust ? SELF | KERN_ROBUST_WAITERS : 2U;
	m->owner = SELF;
	m->count = 1U;
	m->pshared = pshared;
	m->robust = robust;
	release_word = &m->locked;
	if (robust)
		error = zed_robust_unlock(m);
	else
		error = zed_mutex_unlock(m);
	check(error == 0, "an unlock");
	check(wakes == 1, "one wake");
	check_wake(release_word, 1U, pshared ? 0U : KERN_USYNC_PRIVATE);
}

/* A mutex of one process. */
static void
case_mutex(
	void)
{
	mutex_case(0U, 0U);
}

/* A mutex in shared memory, whose wake finds no mapping. */
static void
case_mutex_shared(
	void)
{
	mutex_case(1U, 0U);
}

/* A robust mutex. */
static void
case_robust(
	void)
{
	mutex_case(0U, 1U);
}

/* A robust mutex that is left unrecoverable, which wakes everyone. */
static void
case_robust_dead(
	void)
{
	struct zed_mutex *m;
	int error;

	m = page;
	m->locked = SELF | KERN_ROBUST_WAITERS | KERN_ROBUST_OWNER_DIED;
	m->robust = 1U;
	release_word = &m->locked;
	error = zed_robust_unlock(m);
	check(error == 0, "an unlock");
	check(wakes == 1, "one wake");
	check_wake(release_word, UINT32_MAX, KERN_USYNC_PRIVATE);
}

/* Unlocks a lock that others wait for, as its writer or its last reader. */
static void
rwlock_case(
	unsigned pshared,
	unsigned writer)
{
	struct zed_rwlock *lock;
	int error;

	lock = page;
	lock->sequence = RWLOCK_WAITERS;
	lock->writer = writer;
	lock->readers = 1U - writer;
	lock->pshared = pshared;
	release_word = &lock->guard;
	error = zed_rwlock_unlock(lock);
	check(error == 0, "an unlock");
	check(wakes == 2, "a wake for the guard and one for the lock");
	check_wake(&lock->sequence, UINT32_MAX, pshared ? 0U : KERN_USYNC_PRIVATE);
}

/* The writer of a lock. */
static void
case_rwlock_writer(
	void)
{
	rwlock_case(0U, 1U);
}

/* The last reader of a lock in shared memory. */
static void
case_rwlock_reader(
	void)
{
	rwlock_case(1U, 0U);
}

/* Posts a semaphore that another thread waits for. */
static void
sem_case(
	uint32_t pshared,
	uint32_t waiters)
{
	struct zed_sem *sem;
	int result;

	/* Sets the sticky waiter bit when sleepers are present. */
	sem = page;
	sem->value = waiters != 0U ? SEM_WAITERS_BIT : 0U;
	sem->waiters = waiters;
	sem->pshared = pshared;
	sem->magic = SEM_MAGIC;
	release_word = &sem->value;

	/* Posts the semaphore; the CAS on value takes the page away. */
	result = zed_sem_post(sem);
	check(result == 0, "a post");

	/* A post wakes a sleeper only when the sticky waiter bit was set. */
	if (waiters != 0U) {
		check(wakes == 1, "one wake");
		check_wake(&sem->value, 1U, pshared ? 0U : KERN_USYNC_PRIVATE);
	} else {
		check(wakes == 0, "no wake without waiters");
		check(errno == 0, "errno is left alone");
	}
}

/* A semaphore with a sleeper. */
static void
case_sem(
	void)
{
	sem_case(0U, 1U);
}

/* One without, whose next user takes it without sleeping. */
static void
case_sem_free(
	void)
{
	sem_case(0U, 0U);
}

/* A semaphore in shared memory. */
static void
case_sem_shared(
	void)
{
	sem_case(1U, 1U);
}

/* Waits for a condition that is broadcast and destroyed as the mutex is freed. */
static void
cond_case(
	const struct timespec *absolute,
	int expected_waits)
{
	struct zed_mutex mutex;
	struct zed_cond *cond;
	int error;

	memset(&mutex, 0, sizeof(mutex));
	mutex.locked = 1U;
	mutex.owner = SELF;
	mutex.count = 1U;
	cond = page;
	woken_cond = cond;
	release_word = &mutex.locked;
	error = cond_wait(cond, &mutex, absolute, CLOCK_MONOTONIC);
	check(error == 0, "a wait that was woken");
	check(waits == expected_waits, "the kernel is asked as often as it must be");
	check(mutex.locked == 1U, "the mutex is held again");
}

/* A wait without a limit. */
static void
case_cond(
	void)
{
	cond_case(NULL, 1);
}

/* A wake between the release of the mutex and the wait: the word has moved. */
static void
case_cond_moved(
	void)
{
	wait_answers[0] = -EAGAIN;
	cond_case(NULL, 1);
}

/* A signal handler that runs during the wait, and then the wake. */
static void
case_cond_interrupted(
	void)
{
	wait_answers[0] = -EINTR;
	wait_answers[1] = -EAGAIN;
	cond_case(NULL, 2);
}

/* A wait with one. */
static void
case_cond_timed(
	void)
{
	struct timespec absolute;

	absolute.tv_sec = 1000;
	absolute.tv_nsec = 0;
	cond_case(&absolute, 1);
}

/* Ends a case that has touched the object after its release. */
static void
handler_gone(
	int signo)
{
	(void)signo;
	_exit(2);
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
		page_size = (size_t)sysconf(_SC_PAGESIZE);
		page = mmap(NULL, page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (page == MAP_FAILED)
			_exit(1);
		(void)signal(SIGSEGV, handler_gone);
		(void)signal(SIGBUS, handler_gone);
		errno = 0;
		body();
		check(released, "the object was released");
		fflush(stdout);
		_exit(failures != 0);
	}

	/* Tells the use of the object after its release from other failures. */
	(void)waitpid(child, &status, 0);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 2) {
		printf("FAIL: %s: the object was used after its release\n", name);
		return 0;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: %s\n", name);
		return 0;
	}

	/* Succeeded: only the address was used. */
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
		{ "a mutex", case_mutex },
		{ "a shared mutex", case_mutex_shared },
		{ "a robust mutex", case_robust },
		{ "a robust mutex left unrecoverable", case_robust_dead },
		{ "a lock and its writer", case_rwlock_writer },
		{ "a shared lock and its reader", case_rwlock_reader },
		{ "a semaphore", case_sem },
		{ "a semaphore nobody sleeps on", case_sem_free },
		{ "a shared semaphore", case_sem_shared },
		{ "a condition", case_cond },
		{ "a condition woken before the wait", case_cond_moved },
		{ "a condition and a signal handler", case_cond_interrupted },
		{ "a condition with a time limit", case_cond_timed },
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
	printf("libc-sync-release-host-test: %s, %d of %d cases\n", failed == 0 ? "PASS" : "FAIL", (int)i - failed, (int)i);
	return failed != 0;
}
