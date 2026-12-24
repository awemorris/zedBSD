/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that a waiter of a condition is not held by the next user of the
 * condition's memory, and that no wake is lost with a cancelled waiter.
 *
 * A waiter remembers the word of the condition, frees its mutex and only then
 * asks the kernel to compare the word and sleep.  In that gap the condition may
 * be broadcast, destroyed and made anew at the same address, and waited on
 * again.  The word must then differ from the one the first waiter remembers.
 *
 * Also tests that a waiter of a condition or a semaphore which is cancelled,
 * or leaves without what it waited for, hands the wake on to the next one,
 * and that a barrier may be destroyed and unmapped as soon as one of its
 * threads returns.
 *
 * The functions are cut out of the C library by the shell script beside this
 * file and included here.  Only the racing case of the barrier starts a thread:
 * elsewhere, what the other threads do in the gap is done inside the stand-in
 * for the kernel's wait.
 */

#include <uapi/usync.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The library's names for its marks. */
#define COND_WAITERS		0x80000000U
#define SEM_MAGIC		0x5a53454dU
#define BARRIER_SHARED		1U
#define BARRIER_DESTROYING	2U
#define BARRIER_INSIDE		4U

/* How often the two threads of the racing case meet. */
#define ROUNDS			100000
#undef SEM_VALUE_MAX
#define SEM_VALUE_MAX		2147483647U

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
struct zed_sem {
	volatile uint32_t value;
	volatile uint32_t waiters;
	volatile uint32_t guard;
	uint32_t pshared;
	uint32_t magic;
};
struct zed_barrier {
	volatile uint32_t guard;
	volatile uint32_t sequence;
	unsigned count;
	unsigned trip;
	unsigned pshared;
};
struct zed_barrierattr {
	unsigned pshared;
};

/* What the C library calls on its way through the included functions. */
static intptr_t test_syscall(uintptr_t address, uintptr_t operation, uintptr_t value, uintptr_t timeout, uintptr_t count, uintptr_t flags);
static intptr_t syscall_result(intptr_t result);
static void test_testcancel(void);
static void test_cancel_point(void);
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
int zed_sem_trywait(struct zed_sem *sem);
static void cancel_point(void);
static uintptr_t cancelable_flag(void);
static void __attribute__((unused)) sem_usync_wake(struct zed_sem *sem, int pshared);
static int sem_usync_wait(struct zed_sem *sem, const struct timespec *timeout, clockid_t clock);
static void sem_lock(struct zed_sem *sem);
static void sem_unlock(struct zed_sem *sem);
static int usync_wait_word_flags(volatile uint32_t *address, uint32_t value, const struct timespec *timeout, int pshared);
static void lock_spin(volatile uint32_t *word);
static unsigned __attribute__((unused)) test_fetch_sub(unsigned *word, unsigned value);
int zed_barrier_init(struct zed_barrier *barrier, const struct zed_barrierattr *attr, unsigned count);
int zed_barrier_destroy(struct zed_barrier *barrier);
int zed_barrier_wait(struct zed_barrier *barrier);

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
#define __pthread_cancel_point		test_cancel_point
#define sem_t				struct zed_sem
#define sem_trywait			zed_sem_trywait
#define pthread_barrier_t		struct zed_barrier
#define pthread_barrierattr_t		struct zed_barrierattr
#define pthread_barrier_init		zed_barrier_init
#define pthread_barrier_destroy		zed_barrier_destroy
#define pthread_barrier_wait		zed_barrier_wait
#define __atomic_fetch_sub(word, value, order)	test_fetch_sub(word, value)
#define __syscall6(number, a, b, c, d, e, f)	((void)(number), test_syscall(a, b, c, d, e, f))
#include SECTION_INC
#undef pthread_barrier_t
#undef pthread_barrierattr_t
#undef __atomic_fetch_sub
#undef pthread_mutex_t
#undef pthread_cond_t
#undef pthread_condattr_t
#undef sem_t

/* The name of the running case, and how many of its checks have failed. */
static const char *case_name;
static int failures;

/* The condition and the mutex of the case. */
static struct zed_cond cond;
static struct zed_mutex mutex;

/* What the next wait does before it returns; taken once. */
static void (*wait_hook)(void);

/* What the next wait answers; a hook may change it, and it is then zero again. */
static int wait_answer;

/* The semaphore of the case. */
static struct zed_sem sem;

/* Whether a cancel request is pending, as cancel_pending reports it. */
static int cancel_answer;

/* The steps of the case in order: w wait, L relock, W wake, T testcancel, C cancel point. */
static char events[64];
static int event_count;

/* The word and count of the last wake, and the waiters counted at it and at the last cancel point. */
static uintptr_t wake_address;
static uint32_t wake_waiters;
static uint32_t cancel_waiters;

/* The page that goes when the mutex is freed, or none. */
static void *gone_page;

/* The barrier of the case. */
static struct zed_barrier *barrier;

/* The page that goes when the last thread leaves the barrier, or none, and whether it went. */
static void *barrier_page;
static int barrier_page_taken;

/* The results of the second thread's wait, run inside the first one's. */
static int second_result;

/* The flags of every system call of the case, or-ed together. */
static uintptr_t flags_seen;

/* Whether two real threads run, so that the stand-in only gives up the processor. */
static int threaded;

/* The barrier of the round of the racing case, and the rounds begun and finished. */
static struct zed_barrier *race_barrier;
static unsigned race_round;
static unsigned race_done;

/* How many destroys of the racing case have failed. */
static unsigned race_errors;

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

/* Notes a step of the case. */
static void
record(
	char event)
{
	if (event_count < (int)sizeof(events) - 1)
		events[event_count++] = event;
}

/* Forgets the steps so far. */
static void
forget(
	void)
{
	memset(events, 0, sizeof(events));
	event_count = 0;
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
	int answer;

	(void)timeout;

	/* A wait that returns at once is a wake with nothing moved, which is allowed. */
	if (threaded) {
		(void)sched_yield();
		return 0;
	}

	flags_seen |= flags;
	if (operation == KERN_USYNC_WAIT) {
		waits++;
		wait_value = (uint32_t)value;
		record('w');
		hook = wait_hook;
		wait_hook = NULL;
		if (hook != NULL)
			hook();
		answer = wait_answer;
		wait_answer = 0;
		return answer;
	}

	record('W');
	wakes++;
	wake_address = address;
	wake_waiters = sem.waiters;
	wake_count = count;
	wake_flags = flags;
	return 0;
}

/* A barrier spins before it sleeps; no case needs it to. */
static void
lock_spin(
	volatile uint32_t *word)
{
	(void)word;
}

/* Counts a thread out; the last one takes the barrier's page with it. */
static unsigned
test_fetch_sub(
	unsigned *word,
	unsigned value)
{
	unsigned old;
	int error;

	old = __atomic_fetch_sub(word, value, __ATOMIC_SEQ_CST);
	if (barrier_page != NULL && (old - value) / BARRIER_INSIDE == 0U) {
		error = mprotect(barrier_page, (size_t)sysconf(_SC_PAGESIZE), PROT_NONE);
		check(error == 0, "the page is taken away");
		barrier_page = NULL;
		barrier_page_taken = 1;
	}

	return old;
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

/* A case that cancels only notes where the request would be acted on. */
static void
test_testcancel(
	void)
{
	record('T');
}

/* The same for the cancellation points of the semaphore. */
static void
test_cancel_point(
	void)
{
	record('C');
	cancel_waiters = sem.waiters;
}

/* Frees the mutex for a wait. */
static int
test_unlock(
	struct zed_mutex *m)
{
	int error;

	m->locked = 0U;
	if (gone_page != NULL) {
		error = mprotect(gone_page, (size_t)sysconf(_SC_PAGESIZE), PROT_NONE);
		check(error == 0, "the page is taken away");
	}

	return 0;
}

/* Takes the mutex again after a wait. */
static int
test_relock(
	struct zed_mutex *m)
{
	record('L');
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

/* Whether a request is pending is the case's to say. */
static int
cancel_pending(
	void)
{
	return cancel_answer;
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

/* In a wait: a cancel request arrives. */
static void
hook_cancel(
	void)
{
	cancel_answer = 1;
	forget();
}

/* In a wait: nothing is pending. */
static void
hook_quiet(
	void)
{
	forget();
}

/* A cancelled waiter of a condition takes the mutex, hands the wake on and ends. */
static void
case_cond_cancelled(
	void)
{
	make_cond(0U);
	wait_once(hook_cancel);
	check(strcmp(events, "LWT") == 0, "relock, then a wake, then the end");
	check(wake_address == (uintptr_t)&cond.sequence, "the condition is woken");
	check(wake_count == 1U, "one is woken");
}

/* A waiter with no request wakes nobody and is not tested again. */
static void
case_cond_quiet(
	void)
{
	make_cond(0U);
	wait_once(hook_quiet);
	check(strcmp(events, "L") == 0, "only the mutex is taken again");
}

/* The same as the first, where the condition is gone once the mutex is free. */
static void
case_cond_cancelled_gone(
	void)
{
	struct zed_cond *page_cond;
	size_t page_size;
	int error;

	page_size = (size_t)sysconf(_SC_PAGESIZE);
	page_cond = mmap(NULL, page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	check(page_cond != MAP_FAILED, "a page");
	page_cond->sequence = 0U;
	page_cond->pshared = 0U;
	page_cond->clock = CLOCK_REALTIME;
	gone_page = page_cond;
	cancel_answer = 1;
	mutex.locked = 1U;
	error = cond_wait(page_cond, &mutex, NULL, CLOCK_REALTIME);
	check(error == 0, "a wait that was woken");
	check(wake_address == (uintptr_t)&page_cond->sequence, "the address of the condition is woken");
}

/* Makes the case's semaphore with a value. */
static void
make_sem(
	uint32_t value)
{
	sem.value = value;
	sem.waiters = 0U;
	sem.guard = 0U;
	sem.pshared = 0U;
	sem.magic = SEM_MAGIC;
}

/* A count that is there is taken, and a request after the entry is left. */
static void
case_sem_taken(
	void)
{
	int result;

	make_sem(1U);
	result = sem_wait_common(&sem, CLOCK_REALTIME, NULL);
	check(result == 0, "a wait that took the count");
	check(sem.value == 0U, "the count is taken");
	check(strcmp(events, "C") == 0, "the only cancellation point is at the entry");
}

/* In the second wait: the kernel reports an interruption. */
static void
hook_interrupt(
	void)
{
	wait_answer = -EINTR;
}

/* In the first wait: the kernel reports a wake, with nothing to take. */
static void
hook_spurious(
	void)
{
	wait_hook = hook_interrupt;
}

/* A wake with nothing to take waits again, and only the interruption is a point. */
static void
case_sem_spurious(
	void)
{
	int result;

	make_sem(0U);
	wait_hook = hook_spurious;
	result = sem_wait_common(&sem, CLOCK_REALTIME, NULL);
	check(result == -1 && errno == EINTR, "the interruption is reported");
	check(strcmp(events, "CwwC") == 0, "no point after the wake, one after the interruption");
	check(cancel_waiters == 0U, "no waiter is counted at the point");
}

/* In a wait: a post arrives and the kernel reports an interruption. */
static void
hook_post_interrupt(
	void)
{
	sem.value = 1U;
	wait_answer = -EINTR;
}

/* In a wait: a post arrives and the kernel reports a time out. */
static void
hook_post_timeout(
	void)
{
	sem.value = 1U;
	wait_answer = -ETIMEDOUT;
}

/* A thread that leaves with a count present wakes the next waiter. */
static void
case_sem_handed_on(
	void)
{
	struct timespec absolute;
	int result;

	make_sem(0U);
	wait_hook = hook_post_interrupt;
	result = sem_wait_common(&sem, CLOCK_REALTIME, NULL);
	check(result == -1 && errno == EINTR, "the interruption is reported");
	check(strcmp(events, "CwWC") == 0, "a wake before the cancellation point");
	check(wake_address == (uintptr_t)&sem.value, "the semaphore is woken");
	check(wake_count == 1U, "one is woken");
	check(wake_waiters == 1U, "the thread is still counted at the wake");
	check(sem.value == 1U, "the count is left");

	forget();
	make_sem(0U);
	absolute.tv_sec = 1000;
	absolute.tv_nsec = 0;
	wakes = 0;
	wait_hook = hook_post_timeout;
	result = sem_wait_common(&sem, CLOCK_REALTIME, &absolute);
	check(result == -1 && errno == ETIMEDOUT, "the time out is reported");
	check(strcmp(events, "CwW") == 0, "a wake at the time out");
	check(wakes == 1 && wake_address == (uintptr_t)&sem.value, "the semaphore is woken");
}

/* With no count there is nothing to hand on. */
static void
case_sem_nothing(
	void)
{
	int result;

	make_sem(0U);
	wait_hook = hook_interrupt;
	result = sem_wait_common(&sem, CLOCK_REALTIME, NULL);
	check(result == -1 && errno == EINTR, "the interruption is reported");
	check(strcmp(events, "CwC") == 0, "no wake");
	check(wakes == 0, "nobody is woken");
}

/* Maps a page and makes a barrier for a number of threads in it. */
static void
make_barrier(
	unsigned trip,
	unsigned pshared)
{
	struct zed_barrierattr attr;
	int error;

	barrier = mmap(NULL, (size_t)sysconf(_SC_PAGESIZE), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	check(barrier != MAP_FAILED, "a page");
	attr.pshared = pshared;
	error = zed_barrier_init(barrier, &attr, trip);
	check(error == 0, "the barrier is made");
}

/* One thread, which completes the trip by itself and leaves the page to go. */
static void
case_barrier_one(
	void)
{
	int result;

	make_barrier(1U, 0U);
	barrier_page = barrier;
	result = zed_barrier_wait(barrier);
	check(result == PTHREAD_BARRIER_SERIAL_THREAD, "the thread is the serial one");
	check(barrier_page_taken, "the page went with the last thread");
}

/* In the first thread's wait: the second thread arrives. */
static void
hook_second(
	void)
{
	second_result = zed_barrier_wait(barrier);
}

/* Two threads: the first leaves last and takes the page. */
static void
case_barrier_two(
	void)
{
	int result;

	make_barrier(2U, 0U);
	barrier_page = barrier;
	wait_hook = hook_second;
	result = zed_barrier_wait(barrier);
	check(second_result == PTHREAD_BARRIER_SERIAL_THREAD, "the second is the serial one");
	check(result == 0, "the first is woken");
	check(barrier_page_taken, "the page went with the last thread");
}

/* In the wait: the kernel cannot sleep. */
static void
hook_no_memory(
	void)
{
	wait_answer = -ENOMEM;
}

/* A wait that fails before the trip leaves no trace of the thread. */
static void
case_barrier_error(
	void)
{
	int result;

	make_barrier(2U, 0U);
	wait_hook = hook_no_memory;
	result = zed_barrier_wait(barrier);
	check(result == ENOMEM, "the error is reported");
	check(barrier->count == 0U, "nobody is counted as waiting");
	check(barrier->pshared == 0U, "nobody is counted as inside");
}

/* In the wait: the second thread completes the trip, then the wait fails. */
static void
hook_second_no_memory(
	void)
{
	second_result = zed_barrier_wait(barrier);
	wait_answer = -ENOMEM;
}

/* A failed wait of a trip that completed reports success. */
static void
case_barrier_late_error(
	void)
{
	int result;

	make_barrier(2U, 0U);
	wait_hook = hook_second_no_memory;
	result = zed_barrier_wait(barrier);
	check(second_result == PTHREAD_BARRIER_SERIAL_THREAD, "the second is the serial one");
	check(result == 0, "the first is not told of an error");
	check(barrier->count == 0U, "nobody is counted as waiting");
	check(barrier->pshared == 0U, "nobody is counted as inside");
}

/* In the wait: a destroy while the trip is under way. */
static void
hook_destroy_busy(
	void)
{
	int error;

	error = zed_barrier_destroy(barrier);
	check(error == EBUSY, "a destroy while threads wait is refused");
	check((barrier->pshared & BARRIER_DESTROYING) == 0U, "the barrier is not marked");

	/* The next wait lets the trip complete. */
	wait_hook = hook_second;
}

/* A destroy of a barrier with a waiter. */
static void
case_barrier_busy(
	void)
{
	int result;

	make_barrier(2U, 0U);
	wait_hook = hook_destroy_busy;
	result = zed_barrier_wait(barrier);
	check(result == 0, "a wake without a trip is looked at again");
	check(second_result == PTHREAD_BARRIER_SERIAL_THREAD, "the trip completes");
}

/* In the destroy's wait: the last thread inside leaves. */
static void
hook_leave(
	void)
{
	uint32_t shared;

	shared = barrier->pshared & BARRIER_SHARED;
	check(wait_value == (BARRIER_INSIDE | BARRIER_DESTROYING | shared), "the destroy sleeps on the word it read");
	forget();
#ifdef HAVE_BARRIER_LEAVE
	barrier_leave(barrier, (int)(barrier->pshared & BARRIER_SHARED));
#endif
}

/* A destroy that sleeps for a thread is woken by the leave. */
static void
case_barrier_wake_destroy(
	void)
{
	int result;

#ifndef HAVE_BARRIER_LEAVE
	check(0, "the library has no barrier_leave");
	return;
#endif
	make_barrier(2U, 0U);
	barrier->pshared += BARRIER_INSIDE;
	wait_hook = hook_leave;
	wakes = 0;
	result = zed_barrier_destroy(barrier);
	check(result == 0, "the destroy succeeds");
	check(waits == 1, "the destroy sleeps once");
	check(wakes == 1, "one wake");
	check(wake_address == (uintptr_t)&barrier->pshared, "the destroy is woken");
	check(wake_count == UINT32_MAX, "every sleeper is woken");
}

/* One side of the racing case: waits, and the serial thread destroys and unmaps. */
static void
race_wait(
	struct zed_barrier *met)
{
	int result;
	int error;

	result = zed_barrier_wait(met);
	if (result == PTHREAD_BARRIER_SERIAL_THREAD) {
		error = zed_barrier_destroy(met);
		if (error != 0)
			__atomic_add_fetch(&race_errors, 1U, __ATOMIC_RELAXED);
		(void)munmap(met, (size_t)sysconf(_SC_PAGESIZE));
	} else if (result != 0) {
		__atomic_add_fetch(&race_errors, 1U, __ATOMIC_RELAXED);
	}
}

/* The second thread of the racing case. */
static void *
race_helper(
	void *argument)
{
	unsigned round;

	(void)argument;
	for (round = 1U; round <= ROUNDS; round++) {
		while (__atomic_load_n(&race_round, __ATOMIC_ACQUIRE) != round)
			(void)sched_yield();
		race_wait(race_barrier);
		__atomic_store_n(&race_done, round, __ATOMIC_RELEASE);
	}

	return NULL;
}

/* Two threads meet, and the serial one destroys and unmaps at once. */
static void
case_barrier_race(
	void)
{
	pthread_t helper;
	unsigned round;
	int error;

	threaded = 1;
	error = pthread_create(&helper, NULL, race_helper, NULL);
	check(error == 0, "a second thread");
	for (round = 1U; round <= ROUNDS; round++) {
		make_barrier(2U, 0U);
		race_barrier = barrier;
		__atomic_store_n(&race_round, round, __ATOMIC_RELEASE);
		race_wait(barrier);
		while (__atomic_load_n(&race_done, __ATOMIC_ACQUIRE) != round)
			(void)sched_yield();
	}
	error = pthread_join(helper, NULL);
	check(error == 0, "the second thread ends");
	check(race_errors == 0U, "every wait and destroy succeeds");
}

/* In the wait on the guard: the holder lets go, and the next wait is the second thread's. */
static void
hook_guard(
	void)
{
	barrier->guard = 0U;
	wait_hook = hook_second;
}

/* A shared barrier's waits and wakes are never private. */
static void
case_barrier_shared(
	void)
{
	int result;

	make_barrier(2U, 1U);
	barrier->guard = 2U;
	wait_hook = hook_guard;
	flags_seen = 0U;
	result = zed_barrier_wait(barrier);
	check(result == 0, "the first is woken");
	check(second_result == PTHREAD_BARRIER_SERIAL_THREAD, "the second is the serial one");
#ifdef HAVE_BARRIER_LEAVE
	barrier->pshared += BARRIER_INSIDE;
	wait_hook = hook_leave;
	result = zed_barrier_destroy(barrier);
	check(result == 0, "the destroy succeeds");
#endif
	check(waits >= 2 && wakes >= 2, "the kernel was asked");
	check((flags_seen & KERN_USYNC_PRIVATE) == 0U, "nothing is private");
}

/* In a wait: a cancel request interrupts it. */
static void
hook_cancel_interrupt(
	void)
{
	hook_cancel();
	wait_answer = -EINTR;
}

/* A request that interrupts the wait ends it: the wait is not begun again. */
static void
case_cond_interrupted(
	void)
{
	make_cond(0U);
	wait_once(hook_cancel_interrupt);
	check(strcmp(events, "LWT") == 0, "relock, then a wake, then the end");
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
		{ "9 a cancelled waiter of a condition", case_cond_cancelled },
		{ "10 a waiter with no request", case_cond_quiet },
		{ "11 a cancelled waiter of a condition that is gone", case_cond_cancelled_gone },
		{ "12 a semaphore with a count", case_sem_taken },
		{ "13 a wake of a semaphore with nothing to take", case_sem_spurious },
		{ "14 a count left to the next waiter", case_sem_handed_on },
		{ "15 no count to hand on", case_sem_nothing },
		{ "16 a barrier of one thread", case_barrier_one },
		{ "17 a barrier of two threads", case_barrier_two },
		{ "18 a barrier wait that fails", case_barrier_error },
		{ "19 a barrier wait that fails after the trip", case_barrier_late_error },
		{ "20 a destroy of a barrier in use", case_barrier_busy },
		{ "21 a destroy woken by the last thread", case_barrier_wake_destroy },
		{ "22 a destroy right after the serial return", case_barrier_race },
		{ "23 a shared barrier", case_barrier_shared },
		{ "24 a wait a cancel request interrupts", case_cond_interrupted },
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
