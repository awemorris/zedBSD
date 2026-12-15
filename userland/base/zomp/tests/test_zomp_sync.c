/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the critical, reduction and atomic locks (zomp_sync.h and the
 * __zomp_critical_*, __zomp_reduce_*, __zomp_atomic_* entries).
 *
 * Cases, each with its expected values derived from the specification or
 * by hand:
 *  1. Mutual exclusion counted under contention (teams of 4, 10^5 turns
 *    each, a plain counter, so the total must be 4 * 10^5) for a named
 *    critical, the unnamed one, the reduction lock and the atomic lock, and
 *    for a named critical entered by four program pthreads.
 *  2. Two cache words of the same name share one lock; "unnamed" and NULL do
 *    not; zomp_crit_lookup returns the same lock for the same name, whatever
 *    string holds it; "a" and "b" are different locks; the three lock
 *    kinds are independent of each other, also across threads (a thread
 *    holds one kind, another thread takes the others and finds a new
 *    name); a team of one takes no reduction lock.
 *  3. Two program pthreads, each the primary of its own team of 2, enter the
 *    critical of the same name through different cache words: exclusion
 *    across the teams (counted).
 *  4. After critical and atomic have been used, fork() (the registered
 *    handlers only; the test does not call zomp_sync_fork_* itself): the
 *    child takes and releases the locks, and so does the parent.  A
 *    handler registered by this test before the runtime's runs after the
 *    runtime's prepare handler and before its parent handler, and finds out
 *    that another thread cannot get into the critical table or the atomic
 *    lock while the process is copied.
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../omp.h"
#include "../zomp.h"
#include "../zomp_icv.h"
#include "../zomp_sync.h"
#include "../zomp_test.h"
#include "../zomp_thr.h"

/*
 * The seconds the watchdog allows the whole program, and the same under
 * ThreadSanitizer, which runs several times slower.
 */
#if defined(__SANITIZE_THREAD__)
#define WATCHDOG_SECONDS 300
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define WATCHDOG_SECONDS 300
#endif
#endif
#ifndef WATCHDOG_SECONDS
#define WATCHDOG_SECONDS 60
#endif

/*
 * The turns each thread takes in a counting case, and the threads of a team.
 */
#define TURNS 100000
#define THREADS 4

/*
 * The forks of case 4 for each kind of probe, and the milliseconds the
 * handler waits to see whether the probing thread gets in.
 */
#define FORKS_PER_KIND 5
#define PROBE_WAIT_MS 30

/*
 * The seconds a forked child may take before it is killed.
 */
#define CHILD_SECONDS 10

/*
 * What the threads of a counting case share: the counter (a plain variable,
 * protected only by the lock under test), the cache word and name of a
 * critical, and how many turns each thread takes.
 */
struct counting {
	long *counter;
	void **cache;
	const char *name;
	int turns;
};

/*
 * What a program pthread that opens a team of its own shares with its
 * twin: the counting state of its team and the start line.
 */
struct forker {
	struct counting *counting;
	atomic_int *ready;
};

/*
 * What a thread that probes the locks during a fork() does: go says which
 * lock to try (0 waits, 1 the critical table, 2 the atomic lock), done is 1
 * once the try returned, quit ends the thread.
 */
static atomic_int probe_go;
static atomic_int probe_done;
static atomic_int probe_quit;
static atomic_int probe_serial;

/*
 * Whether the handlers of this test act, which probe the prepare handler
 * starts (the values of probe_go), and what the probe's done flag read
 * inside the prepare and the parent handlers (the main thread both writes
 * and reads them).
 */
static int probe_armed;
static int probe_kind;
static int probe_in_prepare;
static int probe_in_parent;

/*
 * The state of the cross-thread independence case: which lock kind the
 * holder keeps (the HOLD_ values), the flags the two threads of the team
 * pass between them, and how many rounds ran.
 */
#define HOLD_CRITICAL 1
#define HOLD_UNNAMED 2
#define HOLD_ATOMIC 3
#define HOLD_REDUCE 4

static int hold_kind;
static atomic_int hold_taken;
static atomic_int hold_done;
static atomic_int hold_serial;

/*
 * The cache words of the critical constructs the name case uses, one for
 * each construct, as a compiler places them.
 */
static void *cache_named;
static void *cache_other;
static void *cache_unnamed;
static void *cache_unnamed_name;

/* Forward declarations of the static functions. */
static void counting_critical_body(void *ctx, int32_t num);
static void counting_reduce_body(void *ctx, int32_t num);
static void counting_atomic_body(void *ctx, int32_t num);
static void independent_body(void *ctx, int32_t num);
static void hold_body(void *ctx, int32_t num);
static void hold_take_others(int kind);
static void *critical_thread_main(void *argument);
static void *forker_main(void *argument);
static void *probe_main(void *argument);
static void nap(long milliseconds);
static void test_prepare(void);
static void test_parent(void);
static void test_registration(void) __attribute__((constructor(101)));
static void case_exclusion(void);
static void case_names(void);
static void case_hold(void);
static void case_teams(void);
static void case_fork(void);
static int locks_usable(void);
static void probe_round(int kind);

/*
 * Registers this test's fork() handlers before the runtime registers its
 * own (this constructor runs first), so the libc calls the prepare handler
 * after the runtime's and the parent handler before the runtime's.
 */
static void
test_registration(void)
{
	/* Registers the handlers; the child needs none. */
	pthread_atfork(test_prepare, test_parent, NULL);
}

/*
 * Lets the probing thread try a lock while the runtime's prepare handler
 * holds the locks, and records whether it got through.
 */
static void
test_prepare(void)
{
	/* Does nothing when no probe is armed. */
	if (probe_armed == 0)
		return;

	/* Asks the probing thread to try its lock, which the runtime's prepare handler (already run) holds. */
	atomic_store(&probe_go, probe_kind);

	/* Waits long enough for a probe that is not blocked to finish, then looks. */
	nap(PROBE_WAIT_MS);
	probe_in_prepare = atomic_load(&probe_done);
}

/*
 * Records whether the probe got through before the parent's locks are
 * released.
 */
static void
test_parent(void)
{
	/* Does nothing when no probe is armed. */
	if (probe_armed == 0)
		return;

	/* Looks again: the runtime's parent handler has not run yet. */
	probe_in_parent = atomic_load(&probe_done);
}

/*
 * Sleeps for some milliseconds.
 */
static void
nap(
	long milliseconds)
{
	struct timespec duration;

	/* Sleeps. */
	duration.tv_sec = milliseconds / 1000;
	duration.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&duration, NULL);
}

/*
 * The body of a team in the critical counting case: takes the critical
 * lock of the shared name TURNS times, adding one to the shared counter
 * each time.
 */
static void
counting_critical_body(
	void *ctx,
	int32_t num)
{
	struct counting *counting;
	int turn;

	UNUSED_PARAMETER(num);

	counting = ctx;

	/* Adds to the counter inside the critical construct. */
	for (turn = 0;
	     turn < counting->turns;
	     turn++) {
		__zomp_critical_enter(counting->cache, counting->name);
		(*counting->counter)++;
		__zomp_critical_exit(counting->cache);
	}
}

/*
 * The body of a team in the reduction counting case.
 */
static void
counting_reduce_body(
	void *ctx,
	int32_t num)
{
	struct counting *counting;
	int turn;

	UNUSED_PARAMETER(num);

	counting = ctx;

	/* Adds to the counter under the team's reduction lock. */
	for (turn = 0;
	     turn < counting->turns;
	     turn++) {
		__zomp_reduce_enter();
		(*counting->counter)++;
		__zomp_reduce_exit();
	}
}

/*
 * The body of a team in the atomic-lock counting case.
 */
static void
counting_atomic_body(
	void *ctx,
	int32_t num)
{
	struct counting *counting;
	int turn;

	UNUSED_PARAMETER(num);

	counting = ctx;

	/* Adds to the counter under the process-wide atomic lock. */
	for (turn = 0;
	     turn < counting->turns;
	     turn++) {
		__zomp_atomic_enter();
		(*counting->counter)++;
		__zomp_atomic_exit();
	}
}

/*
 * The body of a team in the independence case: holds the reduction lock,
 * the atomic lock, a named critical, the critical "unnamed" and the
 * unnamed critical all at once.  One thread nesting them would stop for
 * ever if two of them were the same lock.
 */
static void
independent_body(
	void *ctx,
	int32_t num)
{
	void *cache_first;
	void *cache_second;
	void *cache_third;
	int turn;

	UNUSED_PARAMETER(ctx);
	UNUSED_PARAMETER(num);

	cache_first = NULL;
	cache_second = NULL;
	cache_third = NULL;

	/*
	 * Finds the three critical locks first, one at a time: finding a lock
	 * takes the table's lock, which no thread may do while it holds the
	 * atomic lock (the fork() handler takes them in the other order).
	 */
	__zomp_critical_enter(&cache_first, "independent");
	__zomp_critical_exit(&cache_first);
	__zomp_critical_enter(&cache_second, "unnamed");
	__zomp_critical_exit(&cache_second);
	__zomp_critical_enter(&cache_third, NULL);
	__zomp_critical_exit(&cache_third);

	/* Takes the five locks in one fixed order, and releases them in the reverse order, again and again. */
	for (turn = 0;
	     turn < 1000;
	     turn++) {
		__zomp_reduce_enter();
		__zomp_atomic_enter();
		__zomp_critical_enter(&cache_first, "independent");
		__zomp_critical_enter(&cache_second, "unnamed");
		__zomp_critical_enter(&cache_third, NULL);
		__zomp_critical_exit(&cache_third);
		__zomp_critical_exit(&cache_second);
		__zomp_critical_exit(&cache_first);
		__zomp_atomic_exit();
		__zomp_reduce_exit();
	}
}

/*
 * Takes and releases every kind of lock but the one a thread holds (the
 * reduction lock of the team included), and a critical of a name that is new (the critical table's lock), without
 * waiting for the holder.
 */
static void
hold_take_others(
	int kind)
{
	char name[32];
	void *cache_fresh;
	void *cache_named_local;
	void *cache_unnamed_local;
	int serial;

	cache_fresh = NULL;
	cache_named_local = NULL;
	cache_unnamed_local = NULL;

	/* Takes a named critical the holder does not hold. */
	if (kind != HOLD_CRITICAL) {
		__zomp_critical_enter(&cache_named_local, "hold-named");
		__zomp_critical_exit(&cache_named_local);
	}

	/* Takes the unnamed critical when the holder does not hold it. */
	if (kind != HOLD_UNNAMED) {
		__zomp_critical_enter(&cache_unnamed_local, NULL);
		__zomp_critical_exit(&cache_unnamed_local);
	}

	/* Takes the atomic lock when the holder does not hold it. */
	if (kind != HOLD_ATOMIC) {
		__zomp_atomic_enter();
		__zomp_atomic_exit();
	}

	/* Takes the team's reduction lock when the holder does not hold it. */
	if (kind != HOLD_REDUCE) {
		__zomp_reduce_enter();
		__zomp_reduce_exit();
	}

	/* Finds a name no thread used, which takes the critical table's lock. */
	serial = atomic_fetch_add(&hold_serial, 1);
	snprintf(name, sizeof(name), "hold-fresh-%d", serial);
	__zomp_critical_enter(&cache_fresh, name);
	__zomp_critical_exit(&cache_fresh);
}

/*
 * The body of the cross-thread independence case, for a team of 2: thread
 * 0 holds one kind of lock until thread 1 has taken all the others.
 */
static void
hold_body(
	void *ctx,
	int32_t num)
{
	void *cache_held;
	int waits;

	UNUSED_PARAMETER(ctx);

	cache_held = NULL;

	/* Thread 0 takes the lock of the kind to hold and says so. */
	if (num == 0) {
		if (hold_kind == HOLD_CRITICAL)
			__zomp_critical_enter(&cache_held, "hold-named");
		if (hold_kind == HOLD_UNNAMED)
			__zomp_critical_enter(&cache_held, NULL);
		if (hold_kind == HOLD_ATOMIC)
			__zomp_atomic_enter();
		if (hold_kind == HOLD_REDUCE)
			__zomp_reduce_enter();
		atomic_store(&hold_taken, 1);

		/* Waits until thread 1 got through (a clash makes it wait for ever, so the wait is bounded and the test sees the flag unset). */
		for (waits = 0;
		     waits < 2000 && atomic_load(&hold_done) == 0;
		     waits++)
			nap(1);

		/* Releases the lock. */
		if (hold_kind == HOLD_CRITICAL)
			__zomp_critical_exit(&cache_held);
		if (hold_kind == HOLD_UNNAMED)
			__zomp_critical_exit(&cache_held);
		if (hold_kind == HOLD_ATOMIC)
			__zomp_atomic_exit();
		if (hold_kind == HOLD_REDUCE)
			__zomp_reduce_exit();
		return;
	}

	/* Thread 1 waits until thread 0 holds its lock, takes the others, and says it got through. */
	while (atomic_load(&hold_taken) == 0)
		sched_yield();
	hold_take_others(hold_kind);
	atomic_store(&hold_done, 1);
}

/*
 * The main function of a program pthread that is not in any team and
 * takes the critical of the shared name.
 */
static void *
critical_thread_main(
	void *argument)
{
	/* Takes the turns like a team's thread does. */
	counting_critical_body(argument, 0);

	/* Ends the thread. */
	return NULL;
}

/*
 * The main function of a program pthread that is the primary of its own
 * team of 2, whose threads count under the shared critical.
 */
static void *
forker_main(
	void *argument)
{
	struct forker *forker;

	forker = argument;

	/* Waits until both program pthreads are ready, so the two teams run together. */
	atomic_fetch_add(forker->ready, 1);
	while (atomic_load(forker->ready) < 2)
		sched_yield();

	/* Opens a team of 2 whose threads both count. */
	__zomp_fork(counting_critical_body, forker->counting, 2, 0);

	/* Ends the thread. */
	return NULL;
}

/*
 * The main function of the probing thread: when told, tries to take the
 * critical table's lock (by looking up a new name) or the atomic lock, and
 * says when it got through.
 */
static void *
probe_main(
	void *argument)
{
	char name[32];
	int kind;
	int serial;

	UNUSED_PARAMETER(argument);

	/* Makes its descriptor now, so no first thread-local access happens inside a lock. */
	zomp_self_get();

	/* Waits for a request and serves it. */
	while (atomic_load(&probe_quit) == 0) {
		kind = atomic_load(&probe_go);
		if (kind == 0) {
			nap(1);
			continue;
		}
		atomic_store(&probe_go, 0);

		/* Looks up a name no thread has used, which takes the table's lock. */
		if (kind == 1) {
			serial = atomic_fetch_add(&probe_serial, 1);
			snprintf(name, sizeof(name), "probe-%d", serial);
			zomp_crit_lookup(name);
		}

		/* Takes and releases the atomic lock. */
		if (kind == 2) {
			__zomp_atomic_enter();
			__zomp_atomic_exit();
		}

		/* Says it got through. */
		atomic_store(&probe_done, 1);
	}

	/* Ends the thread. */
	return NULL;
}

/*
 * Case 1: the exclusion of every kind of lock, counted.
 */
static void
case_exclusion(void)
{
	struct counting counting;
	pthread_t threads[THREADS];
	void *cache;
	long counter;
	int index;
	int error;

	/* A named critical: a team of 4 adds 4 * TURNS times. */
	counter = 0;
	cache = NULL;
	counting.counter = &counter;
	counting.cache = &cache;
	counting.name = "exclusion";
	counting.turns = TURNS;
	__zomp_fork(counting_critical_body, &counting, THREADS, 0);
	CHECK_I64(counter, (long)THREADS * TURNS);

	/* The unnamed critical (a NULL name). */
	counter = 0;
	cache = NULL;
	counting.name = NULL;
	__zomp_fork(counting_critical_body, &counting, THREADS, 0);
	CHECK_I64(counter, (long)THREADS * TURNS);

	/* The reduction lock of a team of 4. */
	counter = 0;
	__zomp_fork(counting_reduce_body, &counting, THREADS, 0);
	CHECK_I64(counter, (long)THREADS * TURNS);

	/* The reduction of a team of one (a region run serially) takes no lock and loses nothing. */
	counter = 0;
	__zomp_fork(counting_reduce_body, &counting, THREADS, ZOMP_FORK_SERIAL);
	CHECK_I64(counter, (long)TURNS);

	/* The atomic lock. */
	counter = 0;
	__zomp_fork(counting_atomic_body, &counting, THREADS, 0);
	CHECK_I64(counter, (long)THREADS * TURNS);

	/* A named critical entered by four program pthreads that are in no team. */
	counter = 0;
	cache = NULL;
	counting.name = "exclusion-pthreads";
	for (index = 0;
	     index < THREADS;
	     index++) {
		error = pthread_create(&threads[index], NULL, critical_thread_main, &counting);
		CHECK_I64(error, 0);
	}
	for (index = 0;
	     index < THREADS;
	     index++)
		pthread_join(threads[index], NULL);
	CHECK_I64(counter, (long)THREADS * TURNS);
}

/*
 * Case 2: names, caches and the independence of the lock kinds.
 */
static void
case_names(void)
{
	pthread_mutex_t *lock_a;
	pthread_mutex_t *lock_b;
	pthread_mutex_t *lock_unnamed;
	pthread_mutex_t *lock_unnamed_name;
	pthread_mutex_t *lock_prefix;
	pthread_mutex_t *lock_x;
	pthread_mutex_t *lock_z;
	char buffer[16];
	int error;

	/* Two caches of the same name come to hold the same lock. */
	cache_named = NULL;
	cache_other = NULL;
	__zomp_critical_enter(&cache_named, "a");
	__zomp_critical_exit(&cache_named);
	__zomp_critical_enter(&cache_other, "a");
	__zomp_critical_exit(&cache_other);
	lock_a = zomp_crit_lookup("a");
	CHECK(cache_named != NULL);
	CHECK(cache_named == cache_other);
	CHECK(cache_named == (void *)lock_a);

	/* The unnamed critical and the name "unnamed" are different locks. */
	cache_unnamed = NULL;
	cache_unnamed_name = NULL;
	__zomp_critical_enter(&cache_unnamed, NULL);
	__zomp_critical_exit(&cache_unnamed);
	__zomp_critical_enter(&cache_unnamed_name, "unnamed");
	__zomp_critical_exit(&cache_unnamed_name);
	lock_unnamed = zomp_crit_lookup(NULL);
	lock_unnamed_name = zomp_crit_lookup("unnamed");
	CHECK(cache_unnamed == (void *)lock_unnamed);
	CHECK(cache_unnamed_name == (void *)lock_unnamed_name);
	CHECK(lock_unnamed != lock_unnamed_name);
	CHECK(lock_unnamed != lock_a);
	CHECK(lock_unnamed_name != lock_a);

	/* A name found again is the same lock whatever string holds it, and a name that only begins like another is a lock of its own. */
	snprintf(buffer, sizeof(buffer), "%s", "a");
	CHECK(zomp_crit_lookup(buffer) == lock_a);
	lock_prefix = zomp_crit_lookup("ab");
	CHECK(lock_prefix != lock_a);
	CHECK(zomp_crit_lookup("ab") == lock_prefix);

	/* The table keeps its own copy of a name: changing the string it was found with changes nothing. */
	snprintf(buffer, sizeof(buffer), "%s", "x1");
	lock_x = zomp_crit_lookup(buffer);
	snprintf(buffer, sizeof(buffer), "%s", "zz");
	lock_z = zomp_crit_lookup(buffer);
	CHECK(lock_x != lock_z);
	CHECK(zomp_crit_lookup("x1") == lock_x);
	CHECK(zomp_crit_lookup("zz") == lock_z);

	/* "a" and "b" are different locks: holding "a", the lock of "b" can be taken. */
	lock_b = zomp_crit_lookup("b");
	CHECK(lock_b != lock_a);
	__zomp_critical_enter(&cache_named, "a");
	error = pthread_mutex_trylock(lock_b);
	CHECK_I64(error, 0);
	if (error == 0)
		pthread_mutex_unlock(lock_b);

	/* The lock of "a" is held: a try on it fails. */
	error = pthread_mutex_trylock(lock_a);
	CHECK_I64(error, EBUSY);
	if (error == 0)
		pthread_mutex_unlock(lock_a);
	__zomp_critical_exit(&cache_named);

	/* Released, the lock of "a" can be taken. */
	error = pthread_mutex_trylock(lock_a);
	CHECK_I64(error, 0);
	if (error == 0)
		pthread_mutex_unlock(lock_a);

	/* The five locks are independent: a team of 4, a team of 2 and a team of one each hold all five at once (a clash stops the program, and the watchdog reports it). */
	__zomp_fork(independent_body, NULL, THREADS, 0);
	__zomp_fork(independent_body, NULL, 2, 0);
	__zomp_fork(independent_body, NULL, THREADS, ZOMP_FORK_SERIAL);
	independent_body(NULL, 0);
}

/*
 * Case 2b: while one thread holds one kind of lock, another thread takes
 * every other kind and finds a new critical name.
 */
static void
case_hold(void)
{
	int kinds[4];
	int index;

	kinds[0] = HOLD_CRITICAL;
	kinds[1] = HOLD_UNNAMED;
	kinds[2] = HOLD_ATOMIC;
	kinds[3] = HOLD_REDUCE;

	/* Runs one team of 2 for each kind held; the second thread must get through before the holder gives up waiting. */
	atomic_init(&hold_serial, 0);
	for (index = 0;
	     index < 4;
	     index++) {
		hold_kind = kinds[index];
		atomic_store(&hold_taken, 0);
		atomic_store(&hold_done, 0);
		__zomp_fork(hold_body, NULL, 2, 0);
		CHECK_I64(atomic_load(&hold_done), 1);
	}
}

/*
 * Case 3: a critical across teams.
 */
static void
case_teams(void)
{
	struct counting countings[2];
	struct forker forkers[2];
	pthread_t threads[2];
	atomic_int ready;
	void *caches[2];
	long counter;
	int index;
	int error;

	/* Two program pthreads open teams of 2 whose threads share one named critical through cache words of their own. */
	counter = 0;
	atomic_init(&ready, 0);
	for (index = 0;
	     index < 2;
	     index++) {
		caches[index] = NULL;
		countings[index].counter = &counter;
		countings[index].cache = &caches[index];
		countings[index].name = "teams";
		countings[index].turns = TURNS;
		forkers[index].counting = &countings[index];
		forkers[index].ready = &ready;
		error = pthread_create(&threads[index], NULL, forker_main, &forkers[index]);
		CHECK_I64(error, 0);
	}
	for (index = 0;
	     index < 2;
	     index++)
		pthread_join(threads[index], NULL);
	CHECK_I64(counter, 4L * TURNS);
	CHECK(caches[0] == caches[1]);
	CHECK(caches[0] != NULL);
}

/*
 * Reports 1 when the calling thread can take and release every kind of
 * lock: the critical of a name it used before and one no thread used, the
 * unnamed critical, the atomic lock and the reduction lock.
 */
static int
locks_usable(void)
{
	void *cache_old;
	void *cache_fresh;
	void *cache_none;

	cache_old = NULL;
	cache_fresh = NULL;
	cache_none = NULL;

	/* Takes a critical of a name used before the fork. */
	__zomp_critical_enter(&cache_old, "exclusion");
	__zomp_critical_exit(&cache_old);

	/* Takes a critical of a name that is new, which changes the table. */
	__zomp_critical_enter(&cache_fresh, "after-fork");
	__zomp_critical_exit(&cache_fresh);

	/* Takes the unnamed critical. */
	__zomp_critical_enter(&cache_none, NULL);
	__zomp_critical_exit(&cache_none);

	/* Takes the atomic lock. */
	__zomp_atomic_enter();
	__zomp_atomic_exit();

	/* Takes the reduction lock of the team of one. */
	__zomp_reduce_enter();
	__zomp_reduce_exit();

	/* Reports that everything was usable (a lock that was not would have stopped the program). */
	return 1;
}

/*
 * Forks once with the probe of kind armed (0 none) and checks the parent,
 * the child and the probe.
 */
static void
probe_round(
	int kind)
{
	pid_t child;
	pid_t waited;
	int status;
	int waits;
	int ok;

	/* Arms the handlers of this test for this round. */
	atomic_store(&probe_done, 0);
	probe_kind = kind;
	probe_armed = kind != 0;
	probe_in_prepare = -1;
	probe_in_parent = -1;

	/* Forks through the registered handlers only. */
	child = fork();
	CHECK(child >= 0);
	if (child < 0)
		return;

	/* The child takes every kind of lock and ends. */
	if (child == 0) {
		check_child_no_core();
		alarm(CHILD_SECONDS);
		ok = locks_usable();
		_exit(ok == 1 ? 0 : 1);
	}

	/* The parent can take every kind of lock too. */
	ok = locks_usable();
	CHECK_I64(ok, 1);

	/* Waits for the probe to get through now that the parent's locks are released. */
	if (kind != 0) {
		for (waits = 0;
		     waits < 5000 && atomic_load(&probe_done) == 0;
		     waits++)
			nap(1);
		CHECK_I64(atomic_load(&probe_done), 1);

		/* The probe had not got through while the locks were held, in the prepare handler or the parent handler. */
		CHECK_I64(probe_in_prepare, 0);
		CHECK_I64(probe_in_parent, 0);
	}
	probe_armed = 0;

	/* The child ended normally. */
	waited = waitpid(child, &status, 0);
	CHECK(waited == child);
	CHECK(WIFEXITED(status));
	CHECK_I64(WEXITSTATUS(status), 0);
}

/*
 * Case 4: fork() after the locks were used.
 */
static void
case_fork(void)
{
	pthread_t thread;
	int round;
	int error;

	/* Starts the probing thread. */
	atomic_init(&probe_go, 0);
	atomic_init(&probe_done, 0);
	atomic_init(&probe_quit, 0);
	atomic_init(&probe_serial, 0);
	error = pthread_create(&thread, NULL, probe_main, NULL);
	CHECK_I64(error, 0);

	/* Forks with no probe, then with a probe of the critical table, then with a probe of the atomic lock. */
	for (round = 0;
	     round < FORKS_PER_KIND;
	     round++)
		probe_round(0);
	for (round = 0;
	     round < FORKS_PER_KIND;
	     round++)
		probe_round(1);
	for (round = 0;
	     round < FORKS_PER_KIND;
	     round++)
		probe_round(2);

	/* Stops the probing thread. */
	atomic_store(&probe_quit, 1);
	pthread_join(thread, NULL);
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Stops the program if a case hangs. */
	check_watchdog(WATCHDOG_SECONDS);

	/* Runs the cases; case 4 comes last because it needs the locks used. */
	case_exclusion();
	case_names();
	case_hold();
	case_teams();
	case_fork();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_sync");
	return status;
}
