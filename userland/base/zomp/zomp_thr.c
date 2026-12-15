/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Thread descriptors, the worker pool, the fork and join of a parallel
 * region, and the runtime's fork() handlers.
 *
 * The one-time setup passes zomp_icv_init the active levels the runtime
 * builds: 1 while a nested parallel region always runs on a team of one.
 */

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "zomp.h"
#include "zomp_bar.h"
#include "zomp_icv.h"
#include "zomp_sync.h"
#include "zomp_test.h"
#include "zomp_thr.h"
#include "zomp_ws.h"

/*
 * The active levels the runtime builds, the value the one-time setup gives
 * zomp_icv_init: a nested parallel region runs on a team of one.
 */
#define LEVELS_SUPPORTED 1

/* The cache of a thread's team objects is indexed by the active level of the new team. */
_Static_assert(ZOMP_ACTIVE_LEVEL_MAX == ZOMP_LEVELS_SUPPORTED_MAX + 1, "team_cache is indexed by active level 1 .. ZOMP_LEVELS_SUPPORTED_MAX");

/*
 * The calling thread's descriptor, NULL until its first use of the
 * runtime.  Set by zomp_self_get; read by the fork() prepare handler
 * without making one.
 */
_Thread_local struct zomp_thread *zomp_self;

/*
 * The process's worker pool, set up by the runtime's one-time setup.
 */
struct zomp_pool zomp_pool;

/*
 * Makes the one-time setup run once per process.
 *
 * Run by the library's constructor, and by zomp_self_get as a guard.  The
 * copy a fork() child gets has the parent's state (done), which is right:
 * the setup's results are copied too.
 */
static pthread_once_t setup_once = PTHREAD_ONCE_INIT;

/*
 * The key whose destructor frees a program thread's descriptor when the
 * thread exits.  Made by the one-time setup, never deleted.
 */
static pthread_key_t self_key;

/*
 * The handle of the dlopen that pins the shared library in memory, or NULL
 * when there is none (a static link, a host build).  Kept for the life of
 * the process, never closed.
 */
static void *libzomp_handle;

/*
 * The descriptor of the thread that is inside fork(), or NULL when that
 * thread has never used the runtime.
 *
 * Written by the prepare handler before it takes any mutex, read by the
 * parent and child handlers, cleared by both.  The C library keeps its
 * handler lock from the prepare handler to the end of the parent and child
 * handlers, so one fork() runs at a time and one variable is enough.
 */
static struct zomp_thread *zomp_fork_self;

/* Forward declarations of the static functions. */
static void runtime_setup(void);
static void runtime_load(void) __attribute__((constructor));
static void runtime_once(void);
static void mutex_init_checked(pthread_mutex_t *mutex);
static void cond_init_checked(pthread_cond_t *cond);
static void mutex_lock_checked(pthread_mutex_t *mutex);
static void mutex_unlock_checked(pthread_mutex_t *mutex);
static void cond_broadcast_checked(pthread_cond_t *cond);
static void cond_wait_checked(pthread_cond_t *cond, pthread_mutex_t *mutex);
static void thread_init(struct zomp_thread *thread);
static void self_destroy(void *arg);
static void fork_prepare(void);
static void fork_parent(void);
static void fork_child(void);
static struct zomp_team *team_take(struct zomp_thread *self, int32_t active_level);
static void team_sync_init(struct zomp_team *team);
static struct zomp_thread *worker_create(int *error);
static uint32_t workers_gather(struct zomp_team *team, uint32_t size_wanted, int *error);
static void tstate_for_team(struct zomp_tstate *state, struct zomp_team *team, int32_t num, uint32_t local_sense, const struct zomp_tstate *saved);
static void run_serial(struct zomp_thread *self, const struct zomp_tstate *saved, zomp_body_fn body, void *ctx);
static void workers_start(struct zomp_team *team, uint32_t sense, const struct zomp_tstate *saved, zomp_body_fn body, void *ctx);
static void workers_wake(void);
static void *worker_main(void *arg);
static void worker_wait(struct zomp_thread *self);
static void join_wait(struct zomp_team *team);
static void workers_release(struct zomp_team *team);

/*
 * Reports the calling thread's descriptor, making it on first use.
 */
struct zomp_thread *
zomp_self_get(void)
{
	struct zomp_thread *self;
	int error;

	/*
	 * A thread that already has a descriptor got it through this
	 * function (or is a worker), so the setup has run in this process:
	 * answers without touching the once-control.
	 */
	self = zomp_self;
	if (self != NULL)
		return self;

	/* Runs the one-time setup if the library's constructor has not (a constructor of the program used OpenMP first). */
	runtime_once();

	/* Allocates the descriptor. */
	self = calloc(1, sizeof(*self));
	if (self == NULL)
		zomp_fatal("cannot allocate the descriptor of a thread");

	/* Makes the thread's initial team and contention group. */
	thread_init(self);

	/* Gives the thread's initial task the ICVs of the initial task. */
	zomp_icv_initial_task(&self->cur.icv);

	/* Registers the descriptor with the key, so the thread's exit frees it. */
	error = pthread_setspecific(self_key, self);
	if (error != 0)
		zomp_fatal("pthread_setspecific failed: %d", error);

	/* Publishes the descriptor to the thread itself. */
	zomp_self = self;

	/* Reports the new descriptor. */
	return self;
}

/*
 * Decides the size of a new team and reserves its workers.
 *
 * Procedure referenced: [OMP52] 10.1.1 (Algorithm 2.1).
 */
uint32_t
zomp_team_size_reserve(
	struct zomp_thread *self,
	int32_t requested,
	int if_false)
{
	_Atomic uint32_t *busy;
	int64_t wanted;
	int64_t procs_free;
	int64_t available;
	uint32_t active;
	uint32_t old_busy;
	uint32_t new_busy;
	int swapped;

	/* The if clause was false: the region runs on the encountering thread alone. */
	if (if_false != 0)
		return 1;

	/* Active levels are at max-active-levels-var: the region is inactive and has a team of one. */
	if (self->cur.icv.active_level >= self->cur.icv.max_active_levels)
		return 1;

	/* Takes the num_threads clause, or the first element of nthreads-var when there is none. */
	if (requested > 0)
		wanted = requested;
	else
		wanted = self->cur.icv.nthreads[0];
	if (wanted < 1)
		wanted = 1;

	/*
	 * With dyn-var true the processors not in use bound the team.  The
	 * count of workers in teams may exceed the processors (teams of
	 * dyn-var false, teams of other program threads), so it is
	 * subtracted in signed 64-bit arithmetic and never goes below one.
	 */
	if (self->cur.icv.dyn != 0) {
		active = atomic_load_explicit(&zomp_pool.active, memory_order_relaxed);
		procs_free = (int64_t)zomp_global.num_procs - (int64_t)active;
		if (procs_free < 1)
			procs_free = 1;
		if (wanted > procs_free)
			wanted = procs_free;
	}

	/*
	 * Bounds the team by the threads thread-limit-var leaves free in the
	 * contention group and reserves its workers in the group's count.
	 * Other threads of the group may fork meanwhile, so the reservation
	 * is a compare-and-swap loop; the counts only count, so relaxed.
	 */
	busy = &self->cur.cg->busy;
	old_busy = atomic_load_explicit(busy, memory_order_relaxed);
	for (;;) {
		available = (int64_t)self->cur.icv.thread_limit - (int64_t)old_busy + 1;
		if (wanted < available)
			available = wanted;
		if (available < 1)
			available = 1;

		/* A team of one reserves nothing. */
		if (available == 1)
			break;

		new_busy = old_busy + (uint32_t)(available - 1);
		swapped = atomic_compare_exchange_weak_explicit(busy, &old_busy, new_busy, memory_order_relaxed, memory_order_relaxed);
		if (swapped != 0)
			break;
	}

	/* Reports the size the team asks for; its workers are reserved when it is above one. */
	return (uint32_t)available;
}

/*
 * Runs a parallel region on a new team.
 *
 * Procedure referenced: [OMP52] 10.1 (parallel construct), 10.1.1
 * (Algorithm 2.1).
 */
void
__zomp_fork(
	zomp_body_fn body,
	void *ctx,
	int32_t num_threads,
	uint32_t flags)
{
	struct zomp_thread *self;
	struct zomp_tstate saved;
	struct zomp_team *team;
	struct zomp_thread **workers;
	int32_t requested;
	int if_false;
	uint32_t wanted;
	uint32_t size;
	uint32_t got;
	uint32_t sense;
	int error;

	/* Finds the calling thread's descriptor before any runtime lock is taken. */
	self = zomp_self_get();

	/* Saves the thread's state whole: the new team's state replaces it until the region ends. */
	saved = self->cur;

	/* A negative num_threads means no clause. */
	requested = num_threads;
	if (requested < 0)
		requested = 0;

	/* Decides how many threads the team asks for; more than one reserves workers in the contention group. */
	if_false = 0;
	if ((flags & ZOMP_FORK_SERIAL) != 0)
		if_false = 1;
	wanted = zomp_team_size_reserve(self, requested, if_false);

	/* A team of one runs the body on the calling thread. */
	if (wanted == 1) {
		run_serial(self, &saved, body, ctx);
		return;
	}

	/* Takes the team object cached for the new team's active level. */
	team = team_take(self, saved.icv.active_level + 1);

	/* Makes room for the workers' pointers. */
	if (team->workers_cap < wanted - 1) {
		workers = realloc(team->workers, (size_t)(wanted - 1) * sizeof(*workers));
		if (workers == NULL)
			zomp_fatal("cannot allocate the workers of a team");

		team->workers = workers;
		team->workers_cap = wanted - 1;
	}

	/* Takes idle workers and creates the missing ones; the team is as large as the workers found. */
	error = 0;
	got = workers_gather(team, wanted, &error);
	size = got + 1;
	zomp_jitter();

	/* Worker creation failed. */
	if (size < wanted) {
		/*
		 * With dyn-var false the algorithm fixes the team's size, so
		 * the program stops with the reason rather than run with
		 * fewer threads than asked for.
		 */
		if (saved.icv.dyn == 0) {
			zomp_fatal("cannot create the %u threads of a parallel region: %s (OMP_DYNAMIC=true allows fewer)",
				   (unsigned int)wanted,
				   strerror(error));
		}

		/* With dyn-var true a smaller team is allowed: gives back the reservation of the workers that are missing. */
		atomic_fetch_sub_explicit(&saved.cg->busy, wanted - size, memory_order_relaxed);

		/* No worker at all: runs as a team of one. */
		if (size == 1) {
			run_serial(self, &saved, body, ctx);
			return;
		}
	}

	/* Counts the workers as in a team, for dyn-var's estimate of the free processors. */
	atomic_fetch_add_explicit(&zomp_pool.active, size - 1, memory_order_relaxed);

	/* Prepares the team for this region; everything is published by the stores that start the workers. */
	team->size = size;
	team->parent = saved.team;
	team->parent_num = saved.num;
	team->primary = self;
	if (team->sync_ready == 0)
		team_sync_init(team);
	sense = zomp_barrier_reset(&team->barrier, size);
	team->ws_live = NULL;
	atomic_store_explicit(&team->join_remaining, size - 1, memory_order_relaxed);
	zomp_jitter();

	/* Starts the workers and wakes those that sleep. */
	workers_start(team, sense, &saved, body, ctx);
	workers_wake();
	zomp_jitter();

	/* Switches the calling thread to the new team as thread 0 and runs its share. */
	tstate_for_team(&self->cur, team, 0, sense, &saved);
	body(ctx, 0);
	zomp_jitter();

	/* Waits until every worker has returned from its body: the end of the region. */
	join_wait(team);
	zomp_jitter();

	/* Leaves the team: restores the thread's state and gives back the reservations. */
	self->cur = saved;
	atomic_fetch_sub_explicit(&saved.cg->busy, size - 1, memory_order_relaxed);
	atomic_fetch_sub_explicit(&zomp_pool.active, size - 1, memory_order_relaxed);

	/* Puts the workers back in the pool. */
	workers_release(team);
}

/*
 * Reports the calling thread's number in its current team.
 */
int32_t
__zomp_thread_num(void)
{
	struct zomp_thread *self;
	int32_t num;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads the thread's number in its current team. */
	num = self->cur.num;

	/* Reports the number. */
	return num;
}

/*
 * Reports the size of the calling thread's current team.
 */
int32_t
__zomp_team_size(void)
{
	struct zomp_thread *self;
	uint32_t size;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Reads the actual size of the current team. */
	size = self->cur.team->size;

	/* Reports the size. */
	return (int32_t)size;
}

/*
 * Waits at the current team's barrier.
 */
void
__zomp_barrier(void)
{
	struct zomp_thread *self;

	/* Finds the calling thread's descriptor. */
	self = zomp_self_get();

	/* Waits for the whole team; a team of one returns at once. */
	zomp_barrier_wait(&self->cur.team->barrier, &self->cur.local_sense, zomp_global.spin_limit);
}

/*
 * Does the one-time setup of the runtime.
 *
 * Runs under pthread_once and takes no runtime lock.
 */
static void
runtime_setup(void)
{
	int error;
	const char *message;

	/* Reads the environment into the ICVs. */
	zomp_icv_init(LEVELS_SUPPORTED);

	/* Makes the pool's mutexes and condition variable. */
	mutex_init_checked(&zomp_pool.list_mutex);
	mutex_init_checked(&zomp_pool.wake_mutex);
	cond_init_checked(&zomp_pool.wake_cond);

	/* Makes the key whose destructor frees a program thread's descriptor. */
	error = pthread_key_create(&self_key, self_destroy);
	if (error != 0)
		zomp_fatal("pthread_key_create failed: %d", error);

	/* Registers the fork() handlers; the C library's table of handlers may be full. */
	error = pthread_atfork(fork_prepare, fork_parent, fork_child);
	if (error != 0)
		zomp_fatal("pthread_atfork failed: %d", error);

	/*
	 * Pins the shared library in memory: the handlers just registered,
	 * the key's destructor and the pool's workers all point into its
	 * code, so it must never be unloaded.  The library is found by its
	 * file name, already loaded; the call fails when there is no such
	 * library (a static link, a host build), which is fine.
	 */
	libzomp_handle = dlopen("libzomp.so", RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);
	if (libzomp_handle == NULL) {
		/* Clears the failure's message, so it does not show up in the program's own next dlerror(). */
		message = dlerror();
		(void)message;
	}
}

/*
 * Runs the one-time setup when the library is loaded.
 *
 * Doing it here, before the program's threads can use OpenMP or call
 * fork(), keeps a fork() child from inheriting a half-done setup.
 */
static void
runtime_load(void)
{
	/* Runs the setup through the same once-control the guard in zomp_self_get uses. */
	runtime_once();
}

/*
 * Runs the one-time setup if it has not run.
 */
static void
runtime_once(void)
{
	int error;

	/* Runs runtime_setup in exactly one thread and waits for it in the others. */
	error = pthread_once(&setup_once, runtime_setup);
	if (error != 0)
		zomp_fatal("pthread_once failed: %d", error);
}

/*
 * Initializes a mutex, stopping the program on failure.
 */
static void
mutex_init_checked(
	pthread_mutex_t *mutex)
{
	int error;

	/* Makes the mutex; the runtime cannot go on without it. */
	error = pthread_mutex_init(mutex, NULL);
	if (error != 0)
		zomp_fatal("pthread_mutex_init failed: %d", error);
}

/*
 * Initializes a condition variable, stopping the program on failure.
 */
static void
cond_init_checked(
	pthread_cond_t *cond)
{
	int error;

	/* Makes the condition variable; the runtime cannot go on without it. */
	error = pthread_cond_init(cond, NULL);
	if (error != 0)
		zomp_fatal("pthread_cond_init failed: %d", error);
}

/*
 * Takes a mutex, stopping the program on failure.
 */
static void
mutex_lock_checked(
	pthread_mutex_t *mutex)
{
	int error;

	/* Takes the mutex; a failure means the runtime's state is corrupt. */
	error = pthread_mutex_lock(mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_lock failed: %d", error);
}

/*
 * Releases a mutex, stopping the program on failure.
 */
static void
mutex_unlock_checked(
	pthread_mutex_t *mutex)
{
	int error;

	/* Releases the mutex; a failure means the runtime's state is corrupt. */
	error = pthread_mutex_unlock(mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock failed: %d", error);
}

/*
 * Wakes every thread waiting on a condition variable, stopping the program
 * on failure.
 */
static void
cond_broadcast_checked(
	pthread_cond_t *cond)
{
	int error;

	/* Wakes all the waiters; several threads wait on one condition variable. */
	error = pthread_cond_broadcast(cond);
	if (error != 0)
		zomp_fatal("pthread_cond_broadcast failed: %d", error);
}

/*
 * Waits on a condition variable with its mutex held, stopping the program
 * on failure.
 */
static void
cond_wait_checked(
	pthread_cond_t *cond,
	pthread_mutex_t *mutex)
{
	int error;

	/* Waits for a broadcast; the caller checks its condition again after every return. */
	error = pthread_cond_wait(cond, mutex);
	if (error != 0)
		zomp_fatal("pthread_cond_wait failed: %d", error);
}

/*
 * Makes a new descriptor's initial team and contention group.
 *
 * The descriptor comes zeroed from calloc.  The thread starts outside every
 * region: its current state is its initial team of one thread, in its own
 * contention group with nothing but itself busy.  A worker's descriptor is
 * given the same, so a worker that forks a child process can be the initial
 * thread of the child.
 */
static void
thread_init(
	struct zomp_thread *thread)
{
	/* Makes the initial team: one thread, its barrier returns at once. */
	thread->initial.size = 1;
	thread->initial.parent = NULL;
	thread->initial.parent_num = 0;
	thread->initial.primary = thread;
	thread->initial.barrier.size = 1;
	atomic_init(&thread->initial.barrier.remaining, 1);

	/* Makes the contention group the thread starts: only the thread itself is busy. */
	atomic_init(&thread->own_cgroup.busy, 1);

	/* Puts the thread outside every region, in its initial team. */
	thread->cur.team = &thread->initial;
	thread->cur.num = 0;
	thread->cur.cg = &thread->own_cgroup;
}

/*
 * Frees the descriptor of a program thread that exits.
 *
 * Called by the C library as the key's destructor, in the exiting thread.
 */
static void
self_destroy(
	void *arg)
{
	struct zomp_thread *self;
	struct zomp_team *team;
	int index;

	self = arg;

	/*
	 * Forgets the descriptor first: a later destructor of the thread that
	 * calls OpenMP then makes a new descriptor (which the C library's
	 * next round of destructors frees) instead of reading this one.
	 */
	zomp_self = NULL;

	/*
	 * Hands the team objects the thread owned to the pool, for any thread
	 * to reuse.  They are never freed, because a late worker may still
	 * touch a team's mutex.  The pool's list links them through parent.
	 */
	mutex_lock_checked(&zomp_pool.list_mutex);

	for (index = 0;
	     index < ZOMP_ACTIVE_LEVEL_MAX;
	     index++) {
		team = self->team_cache[index];
		if (team == NULL)
			continue;

		team->parent = zomp_pool.team_free;
		zomp_pool.team_free = team;
	}

	mutex_unlock_checked(&zomp_pool.list_mutex);

	/* Frees the descriptor. */
	free(self);
}

/*
 * Takes the pool's locks before fork().
 *
 * The C library calls it after it has taken its own locks.  Nothing here
 * creates a thread or loads a library.
 */
static void
fork_prepare(void)
{
	/*
	 * Remembers the forking thread's descriptor before any mutex is
	 * taken.  Only the pointer is read: a thread that never used OpenMP
	 * has none, and none is made.
	 */
	zomp_fork_self = zomp_self;

	/* Takes the pool's mutex, then the critical table's and the atomic lock, so none is held by another thread in the copy. */
	mutex_lock_checked(&zomp_pool.list_mutex);
	zomp_sync_fork_prepare();
}

/*
 * Releases the pool's locks in the parent after fork().
 */
static void
fork_parent(void)
{
	/* Releases the locks in the reverse of the order they were taken in. */
	zomp_sync_fork_parent();
	mutex_unlock_checked(&zomp_pool.list_mutex);

	/* The fork is over: nothing refers to the forking thread any more. */
	zomp_fork_self = NULL;
}

/*
 * Makes the runtime usable in the child after fork().
 *
 * The child has one thread, the one that forked.  It reads no thread-local
 * storage: the library may have been loaded by dlopen, and a first read of
 * its thread-local storage can take the dynamic loader's lock, which the
 * C library gives the child's thread only after the handlers have run.
 */
static void
fork_child(void)
{
	struct zomp_thread *forking;
	int index;

	/* Makes the locks usable: the copy holds them locked by the parent's forking thread. */
	mutex_init_checked(&zomp_pool.list_mutex);
	zomp_sync_fork_child();
	mutex_init_checked(&zomp_pool.wake_mutex);
	cond_init_checked(&zomp_pool.wake_cond);

	/*
	 * Empties the pool: the workers do not exist in the child.  Their
	 * descriptors and the team objects are forgotten, not freed.
	 */
	zomp_pool.idle = NULL;
	zomp_pool.team_free = NULL;
	atomic_store_explicit(&zomp_pool.sleepers, 0, memory_order_relaxed);
	atomic_store_explicit(&zomp_pool.active, 0, memory_order_relaxed);

	/*
	 * Puts the forking thread outside every region again, with no team
	 * objects and a contention group that holds only itself.  A thread
	 * that never used OpenMP has nothing to reset: it makes its
	 * descriptor when it first needs one (its copy of zomp_self is
	 * still NULL).
	 */
	forking = zomp_fork_self;
	if (forking != NULL) {
		for (index = 0;
		     index < ZOMP_ACTIVE_LEVEL_MAX;
		     index++)
			forking->team_cache[index] = NULL;

		atomic_store_explicit(&forking->own_cgroup.busy, 1, memory_order_relaxed);
		forking->cur.team = &forking->initial;
		forking->cur.num = 0;
		forking->cur.local_sense = 0;
		forking->cur.ws_seq = 0;
		forking->cur.ws_cur = NULL;
		forking->cur.ws_kind = 0;
		forking->cur.ws_count = 0;
		forking->cur.ws_chunk = 0;
		forking->cur.static_next = 0;
		forking->cur.static_done = 0;
		forking->cur.cg = &forking->own_cgroup;
	}

	/* The fork is over: nothing refers to the forking thread any more. */
	zomp_fork_self = NULL;
}

/*
 * Takes the team object for a new team of two or more threads.
 *
 * The object is the one cached in the calling thread's team_cache at the
 * new team's active level; when there is none, it comes from the pool's
 * free objects or from malloc.
 */
static struct zomp_team *
team_take(
	struct zomp_thread *self,
	int32_t active_level)
{
	struct zomp_team *team;

	/* The active level of a team of two or more is 1 .. levels supported; anything else is a bug. */
	if (active_level < 1 || active_level >= ZOMP_ACTIVE_LEVEL_MAX)
		zomp_fatal("the active level %d of a new team is out of range", (int)active_level);

	/* Reuses the object this thread used for a team at this level before. */
	team = self->team_cache[active_level];
	if (team != NULL)
		return team;

	/* Takes a free object left by an exited program thread; nothing but memory is touched under the mutex. */
	mutex_lock_checked(&zomp_pool.list_mutex);

	team = zomp_pool.team_free;
	if (team != NULL)
		zomp_pool.team_free = team->parent;

	mutex_unlock_checked(&zomp_pool.list_mutex);

	/* Allocates a new, zeroed object when none was free. */
	if (team == NULL) {
		team = calloc(1, sizeof(*team));
		if (team == NULL)
			zomp_fatal("cannot allocate a team");
	}

	/* Caches the object in the thread, which owns it until it exits. */
	team->parent = NULL;
	self->team_cache[active_level] = team;

	/* Reports the object. */
	return team;
}

/*
 * Initializes the mutexes and condition variables of a team object.
 *
 * Done once per object, the first time it serves a team of two or more
 * threads; never again, because a late worker may still touch them.
 */
static void
team_sync_init(
	struct zomp_team *team)
{
	/* Makes the barrier's mutex and condition variable. */
	zomp_barrier_init(&team->barrier);

	/* Makes the join's blocking hand-off. */
	mutex_init_checked(&team->join_mutex);
	cond_init_checked(&team->join_cond);

	/* Makes the worksharing list's mutex and the reduction lock. */
	mutex_init_checked(&team->ws_mutex);
	mutex_init_checked(&team->reduce_mutex);

	/* Marks the object ready. */
	team->sync_ready = 1;
}

/*
 * Makes one worker thread and its descriptor.
 *
 * The descriptor is fully initialized before pthread_create, which makes
 * the new thread see it.  Reports NULL with the reason in *error when the
 * descriptor, the thread attributes or the thread cannot be made.
 */
static struct zomp_thread *
worker_create(
	int *error)
{
	struct zomp_thread *worker;
	pthread_attr_t attr;
	const pthread_attr_t *attr_pointer;
	int code;

	/* Allocates the descriptor: zeroed, so go and go_seen are 0 and the team cache is empty. */
	worker = calloc(1, sizeof(*worker));
	if (worker == NULL) {
		*error = ENOMEM;
		return NULL;
	}

	/* Makes the worker's initial team and contention group, for use after a fork(). */
	thread_init(worker);

	/* Gives the thread the stack size stacksize-var asks for, if any. */
	attr_pointer = NULL;
	if (zomp_global.stacksize != 0) {
		code = pthread_attr_init(&attr);
		if (code != 0) {
			free(worker);
			*error = code;
			return NULL;
		}

		code = pthread_attr_setstacksize(&attr, zomp_global.stacksize);
		if (code != 0) {
			pthread_attr_destroy(&attr);
			free(worker);
			*error = code;
			return NULL;
		}

		attr_pointer = &attr;
	}

	/* Creates the thread; it waits for the first generation of work. */
	code = pthread_create(&worker->handle, attr_pointer, worker_main, worker);
	if (attr_pointer != NULL)
		pthread_attr_destroy(&attr);
	if (code != 0) {
		free(worker);
		*error = code;
		return NULL;
	}

	/* Succeeded: reports the worker. */
	return worker;
}

/*
 * Collects the workers of a new team: idle ones first, then new ones.
 *
 * team: its workers array has room for size_wanted - 1 pointers.  Stores
 * the workers in team->workers, reports how many were found, and on a
 * shortfall leaves the reason in *error.
 */
static uint32_t
workers_gather(
	struct zomp_team *team,
	uint32_t size_wanted,
	int *error)
{
	struct zomp_thread *worker;
	uint32_t count;
	uint32_t want;
	int fail;

	want = size_wanted - 1;
	count = 0;

	/* Takes idle workers from the pool; nothing but memory is touched under the mutex. */
	mutex_lock_checked(&zomp_pool.list_mutex);

	while (count < want && zomp_pool.idle != NULL) {
		worker = zomp_pool.idle;
		zomp_pool.idle = worker->pool_next;
		team->workers[count] = worker;
		count++;
	}

	mutex_unlock_checked(&zomp_pool.list_mutex);

	/* Creates the workers still missing, outside the pool's mutex: pthread_create may take the dynamic loader's lock. */
	while (count < want) {
		/* The test build can make a creation fail on purpose. */
		fail = zomp_test_create_fail();
		if (fail != 0) {
			*error = EAGAIN;
			break;
		}

		worker = worker_create(error);
		if (worker == NULL)
			break;

		team->workers[count] = worker;
		count++;
	}

	/* Reports how many workers were found. */
	return count;
}

/*
 * Makes the state a thread has in a new team.
 *
 * state: written whole.  num: the thread's number.  local_sense: the
 * barrier sense the team's members start with.  saved: the state of the
 * primary thread before the region; the new team's ICVs and contention
 * group come from it.
 */
static void
tstate_for_team(
	struct zomp_tstate *state,
	struct zomp_team *team,
	int32_t num,
	uint32_t local_sense,
	const struct zomp_tstate *saved)
{
	/* Starts from nothing met yet: no worksharing region, no static schedule state. */
	memset(state, 0, sizeof(*state));

	/* Puts the thread in the new team with its number and barrier sense. */
	state->team = team;
	state->num = num;
	state->local_sense = local_sense;

	/* Keeps the primary thread's contention group. */
	state->cg = saved->cg;

	/* Derives the implicit task's ICVs from the encountering task's. */
	zomp_icv_child(&state->icv, &saved->icv, team->size);
}

/*
 * Runs a parallel region on a team of one thread, the calling thread.
 *
 * saved: the thread's state before the region.  The team lives on this
 * function's stack and uses no mutex; the thread returns to saved after.
 */
static void
run_serial(
	struct zomp_thread *self,
	const struct zomp_tstate *saved,
	zomp_body_fn body,
	void *ctx)
{
	struct zomp_team team;

	/* Makes the team of one: zeroed, then the fields a thread of it reads. */
	memset(&team, 0, sizeof(team));
	team.size = 1;
	team.parent = saved->team;
	team.parent_num = saved->num;
	team.primary = self;
	team.barrier.size = 1;
	atomic_init(&team.barrier.remaining, 1);

	/* Switches to the team of one as thread 0 and runs the body. */
	tstate_for_team(&self->cur, &team, 0, 0, saved);
	body(ctx, 0);

	/* Leaves the team: restores the state the thread had. */
	self->cur = *saved;
}

/*
 * Starts every worker of a new team on its share of the region.
 *
 * Writes each worker's starting state, body and context and then raises
 * its go generation with a sequentially consistent store, which publishes
 * the writes (and the team's) to the worker and pairs with the sleepers
 * count in workers_wake.
 */
static void
workers_start(
	struct zomp_team *team,
	uint32_t sense,
	const struct zomp_tstate *saved,
	zomp_body_fn body,
	void *ctx)
{
	struct zomp_thread *worker;
	uint32_t index;
	uint32_t generation;

	/* Starts workers 1 .. size - 1. */
	for (index = 1;
	     index < team->size;
	     index++) {
		worker = team->workers[index - 1];

		/* Writes what the worker takes over: the worker is idle, so nobody reads these now. */
		tstate_for_team(&worker->start, team, (int32_t)index, sense, saved);
		worker->body = body;
		worker->ctx = ctx;

		/* Raises the generation, the only word the worker polls; only this thread writes it. */
		generation = atomic_load_explicit(&worker->go, memory_order_relaxed);
		generation = generation + 1;
		atomic_store_explicit(&worker->go, generation, memory_order_seq_cst);
		zomp_jitter();
	}
}

/*
 * Wakes the workers that blocked waiting for work.
 *
 * Reads the sleepers count after the go stores, both sequentially
 * consistent: a worker that announced itself before is seen here and woken,
 * and one that announces itself later sees its go.
 */
static void
workers_wake(void)
{
	uint32_t sleepers;

	/* Nobody sleeps: the workers that poll will see their go. */
	sleepers = atomic_load_explicit(&zomp_pool.sleepers, memory_order_seq_cst);
	if (sleepers == 0)
		return;

	/* Wakes every sleeper under the mutex; each checks its own go again. */
	mutex_lock_checked(&zomp_pool.wake_mutex);

	cond_broadcast_checked(&zomp_pool.wake_cond);

	mutex_unlock_checked(&zomp_pool.wake_mutex);
}

/*
 * The thread function of a pool worker: takes a generation of work, runs
 * it, counts itself off at the join, and waits again.  Never returns.
 */
static void *
worker_main(
	void *arg)
{
	struct zomp_thread *self;
	struct zomp_team *team;
	zomp_body_fn body;
	void *ctx;
	uint32_t remaining;
	uint32_t sleeping;

	self = arg;

	/* The first step: makes the thread's own descriptor the one the runtime finds, so it never makes a second one. */
	zomp_self = self;

	/* Takes work for ever. */
	for (;;) {
		/* Waits until the primary thread starts a new generation. */
		worker_wait(self);
		zomp_jitter();

		/* Takes over the starting state and copies what the join needs into locals: after the join the descriptor is not read again. */
		self->cur = self->start;
		team = self->cur.team;
		body = self->body;
		ctx = self->ctx;

		/* Runs the worker's share of the region. */
		body(ctx, self->cur.num);
		zomp_jitter();

		/* Counts itself off; the last to finish wakes the primary thread if it blocked. */
		remaining = atomic_fetch_sub_explicit(&team->join_remaining, 1, memory_order_seq_cst);
		if (remaining == 1) {
			sleeping = atomic_load_explicit(&team->join_sleeping, memory_order_seq_cst);
			if (sleeping != 0) {
				mutex_lock_checked(&team->join_mutex);
				cond_broadcast_checked(&team->join_cond);
				mutex_unlock_checked(&team->join_mutex);
			}
		}
		zomp_jitter();
	}

	/* Not reached: a worker lives as long as the process. */
	return NULL;
}

/*
 * Waits until the worker's go generation moves past the one it has seen.
 *
 * Polls a limited number of times and then blocks on the pool's condition
 * variable.  The blocking hand-off cannot lose a wake-up: the worker adds
 * itself to the sleepers and then reads go, the primary stores go and then
 * reads the sleepers, all sequentially consistent.
 */
static void
worker_wait(
	struct zomp_thread *self)
{
	uint32_t poll;
	uint32_t seen;

	/* Polls for the new generation. */
	for (poll = 0;
	     poll < zomp_global.spin_limit;
	     poll++) {
		seen = atomic_load_explicit(&self->go, memory_order_acquire);
		if (seen != self->go_seen) {
			self->go_seen = seen;
			return;
		}

		/* Gives way to other threads now and then. */
		zomp_spin_hint(poll);
		zomp_jitter();
	}

	/* Announces itself as a sleeper and reads go again. */
	mutex_lock_checked(&zomp_pool.wake_mutex);

	atomic_fetch_add_explicit(&zomp_pool.sleepers, 1, memory_order_seq_cst);
	zomp_jitter();
	seen = atomic_load_explicit(&self->go, memory_order_seq_cst);

	/* Waits for a broadcast; every worker wakes and checks its own go. */
	while (seen == self->go_seen) {
		cond_wait_checked(&zomp_pool.wake_cond, &zomp_pool.wake_mutex);
		seen = atomic_load_explicit(&self->go, memory_order_seq_cst);
	}

	/* Withdraws from the sleepers; nothing is ordered after this, so relaxed is enough. */
	atomic_fetch_sub_explicit(&zomp_pool.sleepers, 1, memory_order_relaxed);

	mutex_unlock_checked(&zomp_pool.wake_mutex);

	/* Takes the generation it saw. */
	self->go_seen = seen;
}

/*
 * Waits until every worker of the team has returned from its body.
 *
 * Polls a limited number of times and then blocks.  The primary thread
 * announces itself in join_sleeping and then reads join_remaining; the last
 * worker's decrement and its read of join_sleeping are the counterpart (all
 * sequentially consistent), so a wake-up is not lost.
 */
static void
join_wait(
	struct zomp_team *team)
{
	uint32_t poll;
	uint32_t remaining;

	/* Polls for the last worker. */
	for (poll = 0;
	     poll < zomp_global.spin_limit;
	     poll++) {
		remaining = atomic_load_explicit(&team->join_remaining, memory_order_acquire);
		if (remaining == 0)
			return;

		/* Gives way to other threads now and then. */
		zomp_spin_hint(poll);
		zomp_jitter();
	}

	/* Announces that the primary thread blocks and reads the count again. */
	mutex_lock_checked(&team->join_mutex);

	atomic_store_explicit(&team->join_sleeping, 1, memory_order_seq_cst);
	zomp_jitter();
	remaining = atomic_load_explicit(&team->join_remaining, memory_order_seq_cst);

	/* Waits for the last worker's broadcast, checking the count after every wake-up. */
	while (remaining != 0) {
		cond_wait_checked(&team->join_cond, &team->join_mutex);
		remaining = atomic_load_explicit(&team->join_remaining, memory_order_seq_cst);
	}

	/* Withdraws the announcement under the mutex, so a broadcast of a late worker finds no one who needs it. */
	atomic_store_explicit(&team->join_sleeping, 0, memory_order_relaxed);

	mutex_unlock_checked(&team->join_mutex);
}

/*
 * Puts the workers of a finished team back in the pool.
 */
static void
workers_release(
	struct zomp_team *team)
{
	struct zomp_thread *worker;
	uint32_t index;

	/* Links each worker at the head of the idle list; nothing but memory is touched under the mutex. */
	mutex_lock_checked(&zomp_pool.list_mutex);

	for (index = 0;
	     index + 1 < team->size;
	     index++) {
		worker = team->workers[index];
		worker->pool_next = zomp_pool.idle;
		zomp_pool.idle = worker;
	}

	mutex_unlock_checked(&zomp_pool.list_mutex);
}
