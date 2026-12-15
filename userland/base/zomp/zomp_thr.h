/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Threads, teams, the pool of worker threads, and the fork and join of a
 * parallel region.
 *
 * Every thread that uses the runtime has a descriptor (struct
 * zomp_thread), found through the thread-local pointer zomp_self.  Its
 * current state (cur) says which team the thread is in and holds the ICVs
 * of its implicit task; entering a parallel region saves cur whole and
 * switches to the new team, leaving it restores the saved copy, so a nested
 * team never disturbs the state of the enclosing one ([OMP52] 10.1).
 *
 * A parallel region of more than one thread takes a team object of the
 * encountering thread (cached per active level), takes idle workers from
 * the process's pool or creates them, starts each worker by bumping its go
 * generation, runs thread 0's share itself and then waits until every
 * worker has counted itself off (the join).  Workers go back to the pool.
 * Team objects and worker descriptors are never freed while the process
 * lives, because a late worker may still touch them.
 */

#ifndef ZOMP_ZOMP_THR_H
#define ZOMP_ZOMP_THR_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#include "zomp.h"
#include "zomp_bar.h"
#include "zomp_icv.h"
#include "zomp_ws.h"

/*
 * The bound of the per-thread team cache, indexed by the new team's active
 * level 1 .. ZOMP_LEVELS_SUPPORTED_MAX (index 0 is unused).
 */
#define ZOMP_ACTIVE_LEVEL_MAX (ZOMP_LEVELS_SUPPORTED_MAX + 1)

struct zomp_team;

/*
 * A contention group: the initial thread of a program's thread and every
 * thread that works for it, directly or in nested teams ([OMP52] 10.1.1).
 *
 * Embedded in the descriptor of the thread that started it (the initial
 * thread or a program's own pthread), so it lives as long as that
 * descriptor; only threads of that thread's regions use it, and those end
 * before the thread does.
 *   busy: the threads of the group that are running, the initial thread
 *     included (1 when no region is active).  A fork reserves its workers
 *     with a compare-and-swap loop before it creates them and gives them
 *     back after the join (relaxed: it only counts).
 */
struct zomp_cgroup {
	_Atomic uint32_t busy;
};

/*
 * A thread's state within its current team: what fork saves whole and
 * join restores.
 *
 * Read and written only by the thread itself (a worker's starting copy is
 * written by its primary before the worker is started; see start).
 *   team: the current team; outside every region, the thread's initial
 *     team (size 1).
 *   num: the thread's number in team, 0 .. size - 1.
 *   local_sense: the thread's own barrier sense for team (zomp_bar.h).
 *   ws_seq: the worksharing regions the thread has met in team (zomp_ws.h).
 *   ws_cur: the descriptor of the current worksharing region, NULL when
 *     none or when the region needs no descriptor.
 *   ws_kind, ws_count, ws_chunk: the resolved kind, count and chunk of the
 *     current loop when it has no descriptor (static without ordered).
 *   static_next: the next round of a static loop with a chunk.
 *   static_done: a static loop without a chunk has handed out its block.
 *   cg: the contention group of the current task; a fork copies the
 *     primary thread's value into every member.
 *   icv: the ICVs of the current implicit task.
 */
struct zomp_tstate {
	struct zomp_team *team;
	int32_t num;
	uint32_t local_sense;
	uint64_t ws_seq;
	struct zomp_ws *ws_cur;
	uint32_t ws_kind;
	uint64_t ws_count;
	uint64_t ws_chunk;
	uint64_t static_next;
	int static_done;
	struct zomp_cgroup *cg;
	struct zomp_task_icv icv;
};

/*
 * One team: the threads that run one parallel region together.
 *
 * A team of two or more threads lives in a team object owned by its
 * primary thread (team_cache), reused by that thread's later regions at the
 * same active level, and never freed.  Its mutexes and condition variables
 * are initialized once, when the object is first used for such a team
 * (sync_ready), and never again.  A team of one lives on the stack of
 * __zomp_fork (or inside a thread descriptor, the initial team) and uses no
 * mutex at all.
 *   size: the actual number of threads (after any failure to create
 *     workers), 1 or more.
 *   parent: the enclosing team (one per nesting level, teams of one
 *     included); NULL for an initial team.
 *   parent_num: the primary thread's number in parent (for
 *     omp_get_ancestor_thread_num); 0 for an initial team.
 *   primary: the descriptor of thread 0.
 *   workers: workers[i - 1] is thread i (1 .. size - 1); read and written by
 *     the primary only.  workers_cap: its length; grown with realloc
 *     (failure: zomp_fatal).
 *   barrier: the team's explicit and implicit barriers (not the join).
 *   join_remaining: workers whose body has not returned yet.
 *   join_sleeping: 1 while the primary is blocked waiting for the join.
 *   join_mutex, join_cond: the join's blocking hand-off.
 *   ws_mutex: guards ws_live and ws_free.
 *   ws_live: descriptors in use, by sequence number.  ws_free: reusable
 *     descriptors.
 *   ws_one: the only descriptor of a team of one.
 *   reduce_mutex: the reduction lock (__zomp_reduce_enter); unused by a team
 *     of one.
 *   copy_src: the copyprivate data of the team's latest single
 *     (__zomp_copyprivate): stored by the thread that ran the single
 *     (release) before the team's barrier, read by every thread after it
 *     (acquire).  The caller's second barrier ends every read before the
 *     next store.  Needs no initial value (always stored before it is
 *     read).
 *   sync_ready: the mutexes and condition variables (barrier's included)
 *     are initialized.
 */
struct zomp_team {
	uint32_t size;
	struct zomp_team *parent;
	int32_t parent_num;
	struct zomp_thread *primary;
	struct zomp_thread **workers;
	uint32_t workers_cap;
	struct zomp_barrier barrier;
	_Atomic uint32_t join_remaining;
	_Atomic uint32_t join_sleeping;
	pthread_mutex_t join_mutex;
	pthread_cond_t join_cond;
	pthread_mutex_t ws_mutex;
	struct zomp_ws *ws_live;
	struct zomp_ws *ws_free;
	struct zomp_ws ws_one;
	pthread_mutex_t reduce_mutex;
	void *_Atomic copy_src;
	int sync_ready;
};

/*
 * The runtime's view of one thread.
 *
 * A thread that is not a pool worker (the initial thread, a program's own
 * pthread) gets one from zomp_self_get on its first use of the runtime;
 * it is freed by the thread-specific-data destructor when the thread
 * exits.  A pool worker's descriptor is made by the fork that creates the
 * worker, fully initialized before pthread_create, and never freed.
 *   cur: the current state (struct zomp_tstate), the thread's own.
 *   team_cache: team objects this thread is primary of, by the new team's
 *     active level (1 .. levels_supported); entries stay for reuse.
 *   initial: the initial team (size 1) of a thread that is not a worker.
 *   own_cgroup: the contention group a thread that is not a worker starts.
 *   go: workers only; the work generation, raised by the primary that
 *     starts the worker (a 32-bit counter: a worker never has more than
 *     one generation it has not taken, so wrapping is harmless).  The
 *     worker's wait and the primary's wake-up are a Dekker-form hand-off
 *     with zomp_pool.sleepers, the same as the barrier's (zomp_bar.h).
 *   go_seen: workers only; the last generation the worker took (its own).
 *   start: workers only; the state the worker copies into cur when it
 *     takes a generation; written by the primary before raising go.
 *   body, ctx: workers only; what to run, written with start.
 *   handle: workers only; the pthread.
 *   pool_next: the link of the pool's idle list (under its list_mutex).
 */
struct zomp_thread {
	struct zomp_tstate cur;
	struct zomp_team *team_cache[ZOMP_ACTIVE_LEVEL_MAX];
	struct zomp_team initial;
	struct zomp_cgroup own_cgroup;
	_Atomic uint32_t go;
	uint32_t go_seen;
	struct zomp_tstate start;
	zomp_body_fn body;
	void *ctx;
	pthread_t handle;
	struct zomp_thread *pool_next;
};

/*
 * The process's pool of idle worker threads and the wake-up of workers.
 *
 * One instance (zomp_pool), initialized by the runtime's one-time setup.
 *   list_mutex: guards idle and team_free; nothing but memory reads and
 *     writes, malloc, free, realloc and mutex or condition initialization
 *     happens while it is held (no pthread_create, no first touch of
 *     thread-local storage), because the fork() prepare handler takes it
 *     while the C library's loader lock is held.
 *   idle: workers not in any team (linked by pool_next).
 *   team_free: team objects of program threads that have exited, for
 *     reuse.
 *   sleepers: workers blocked waiting for a generation (the Dekker
 *     counterpart of go).
 *   active: workers in a team, for the dyn-var thread count (relaxed, an
 *     estimate).
 *   wake_mutex, wake_cond: the workers' blocking hand-off.
 */
struct zomp_pool {
	pthread_mutex_t list_mutex;
	struct zomp_thread *idle;
	struct zomp_team *team_free;
	_Atomic uint32_t sleepers;
	_Atomic uint32_t active;
	pthread_mutex_t wake_mutex;
	pthread_cond_t wake_cond;
};

/*
 * The calling thread's descriptor, or NULL before its first use of the
 * runtime.  Use zomp_self_get except in the fork() handlers.
 *
 * Written only by its own thread: by zomp_self_get when it makes the
 * descriptor; by a worker, to its own descriptor, as the first step of the
 * worker's thread function (before any other runtime code, so that the
 * worker never makes a second descriptor); and set to NULL by the
 * thread-specific-data destructor before it frees the descriptor (a later
 * destructor that calls OpenMP gets a new descriptor, which the C
 * library's next round of destructors frees).
 * Hidden: only the runtime's own objects read it, so a position-independent
 * build reaches it through the local-dynamic model (not initial-exec, which
 * a library loaded by dlopen cannot use).
 */
extern _Thread_local struct zomp_thread *zomp_self __attribute__((__visibility__("hidden")));

/*
 * The process's worker pool.  Fields are guarded as struct zomp_pool says.
 */
extern struct zomp_pool zomp_pool;

/*
 * The runtime's one-time setup (zomp_thr.c, static).
 *
 * Runs once per process under pthread_once, holding no runtime lock:
 *   1. zomp_icv_init with the active levels the runtime builds (1 while
 *      nested teams are serialized).
 *   2. The pool's mutexes and condition variables.
 *   3. pthread_key_create of the key whose destructor frees a program
 *      thread's descriptor.  A failure stops the program (zomp_fatal).
 *   4. pthread_atfork with the runtime's prepare, parent and child
 *      handlers.  A failure (the C library's table of handlers is full)
 *      stops the program (zomp_fatal).
 *   5. dlopen("libzomp.so", RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE), once
 *      (the C library takes RTLD_NOLOAD only with RTLD_NOW or RTLD_LAZY;
 *      the object is found by its file name, already loaded): the shared
 *      library is then never unloaded, so the fork() handlers, the key's
 *      destructor and the pool's workers never point into unmapped code.
 *      The handle is kept, never closed.  A failure (a program linked with
 *      -static, a host build, the runtime linked into another object) is
 *      ignored, and dlerror() is called once to clear its message.
 * It is called from a constructor of the library (__attribute__
 * ((constructor))), so that the setup is done when the library is loaded:
 * at the program's start, before any thread of the program can use
 * OpenMP or fork() while the setup is half done.  zomp_self_get calls it
 * again through the same pthread_once, as a guard for a constructor of the
 * program that uses OpenMP before the library's constructor has run (a
 * statically linked program runs the constructors in link order).  A
 * fork() by another thread while dlopen() runs the library's constructors
 * is not supported (the dynamic loader runs every object's constructors
 * outside its lock, so the child has a half-initialized object of any
 * kind).
 */

/*
 * Reports the calling thread's descriptor, making it on first use.
 *
 * Runs the one-time setup above through its pthread_once first (it
 * returns at once when the constructor has run it).
 * A thread without a descriptor gets one from malloc (zomp_fatal when that
 * fails): cur.team = its initial team (size 1, parent NULL, parent_num 0,
 * barrier of size 1, sync_ready 0), num 0, cur.cg = its own_cgroup with
 * busy 1, cur.icv from zomp_icv_initial_task, team_cache all NULL, and is
 * registered with the key.
 * Every entry of the runtime calls it before taking any runtime lock, so
 * the first read of the thread-local zomp_self never happens under one.
 */
struct zomp_thread *zomp_self_get(void);

/*
 * Decides how many threads a new team asks for and reserves them in the
 * contention group ([OMP52] 10.1.1, Algorithm 2.1).
 *
 * self: the encountering thread.  requested: the num_threads clause value
 * (1 or more) or 0 for none.  if_false: the if clause was false.
 * Returns n (1 or more):
 *   1. if_false: 1.
 *   2. cur.icv.active_level >= cur.icv.max_active_levels: 1.
 *   3. wanted = requested, or cur.icv.nthreads[0] when requested is 0.
 *   4. dyn true: wanted = min(wanted, max(1, num_procs - active)) with
 *      active = load(pool.active, relaxed), computed in int64_t
 *      ((int64_t)zomp_global.num_procs - (int64_t)active), because
 *      active may exceed num_procs (teams of dyn false, or of other
 *      program threads).
 *   5. In a compare-and-swap loop on cur.cg->busy, in int64_t: avail =
 *      thread_limit - busy + 1; n = min(wanted, avail), at least 1; when
 *      n > 1, add n - 1 to busy (relaxed).  When dyn is false and wanted
 *      exceeds avail the team gets avail threads (the choice left to the
 *      implementation).
 * When n > 1, n - 1 is reserved in busy; the caller gives back what it does
 * not use and, after the join, the rest.
 *
 * Procedure referenced: [OMP52] 10.1.1 (Algorithm 2.1).
 */
uint32_t zomp_team_size_reserve(struct zomp_thread *self, int32_t requested, int if_false);

#endif
