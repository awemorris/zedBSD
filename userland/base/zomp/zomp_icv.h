/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The internal control variables (ICVs) of the OpenMP runtime, the
 * environment variables that set their initial values, and the helpers
 * every module of the runtime shares.
 *
 * The ICVs whose scope is global ([OMP52] Table 2.1) are read from the
 * environment once per process and stay unchanged afterwards.  The ICVs of
 * a data environment belong to a task: the runtime keeps them in each
 * thread's current state (the implicit task of the thread in its team) and
 * copies them to the implicit tasks of a new team.
 *
 * Conventions of the whole runtime:
 *   - The runtime is written in C11 (<stdatomic.h>, _Thread_local) against
 *     the public interfaces of the C library only (pthreads, sysconf,
 *     clock_gettime, malloc).
 *   - A resource the specification does not let fail (memory for a
 *     worksharing descriptor, a lock, a critical name; a worker thread when
 *     dyn-var is false) stops the program through zomp_fatal: one line on
 *     the standard error and abort().  The runtime never goes on with a
 *     wrong result silently.
 *   - Counts and sizes that come from the program (num_threads, chunk
 *     sizes, iteration counts) are computed in a type wide enough to hold
 *     every intermediate value; no arithmetic wraps unless a comment says
 *     the wrap is intended.
 *   - Every global name of the runtime begins with zomp_ or __zomp_ (the
 *     binary interface) or omp_ (the specification's routines); only the
 *     latter two leave the shared library (exports.map).
 */

#ifndef ZOMP_ZOMP_ICV_H
#define ZOMP_ZOMP_ICV_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/*
 * The most elements nthreads-var keeps.  OMP_NUM_THREADS with more is
 * rejected as malformed (the default stays).  Eight covers every nesting
 * level the runtime can build.
 */
#define ZOMP_NTHREADS_LIST_MAX 8

/*
 * The most nested active parallel regions the runtime may ever build; the
 * number it builds now (levels_supported) is at most this.
 */
#define ZOMP_LEVELS_SUPPORTED_MAX 8

/* The default thread-limit-var: the most threads of one contention group. */
#define ZOMP_THREAD_LIMIT_DEFAULT 1024

/*
 * How many times a waiting thread polls before it blocks, by wait policy
 * (OMP_WAIT_POLICY, [OMP52] 21.2.3).  passive blocks at once; active polls
 * long; with no policy the runtime polls a little.  A poll is one atomic
 * load followed by zomp_spin_hint.
 */
#define ZOMP_SPIN_PASSIVE 0u
#define ZOMP_SPIN_DEFAULT (1u << 12)
#define ZOMP_SPIN_ACTIVE (1u << 20)

/* A spinning thread yields the processor once in this many polls. */
#define ZOMP_SPIN_YIELD_INTERVAL 64u

/* The longest affinity-format-var kept, terminating NUL included. */
#define ZOMP_AFFINITY_FORMAT_MAX 256

/*
 * The wait policy of OMP_WAIT_POLICY ([OMP52] 21.2.3), wait-policy-var.
 */
enum zomp_wait_policy {
	ZOMP_WAIT_DEFAULT = 0,
	ZOMP_WAIT_ACTIVE = 1,
	ZOMP_WAIT_PASSIVE = 2
};

/*
 * What OMP_DISPLAY_ENV asks for at the start ([OMP52] 21.7).
 */
enum zomp_display_env {
	ZOMP_DISPLAY_ENV_FALSE = 0,
	ZOMP_DISPLAY_ENV_TRUE = 1,
	ZOMP_DISPLAY_ENV_VERBOSE = 2
};

/*
 * The ICVs of one data environment (a task), [OMP52] Table 2.1 entries of
 * data-environment scope.
 *
 * One instance lives in each thread's current state for its implicit task
 * and is written only by that thread; a new team's implicit tasks get a
 * copy made by zomp_icv_child.  Ranges:
 *   nthreads: nthreads-var, a list of nthreads_count numbers (1 to
 *     ZOMP_NTHREADS_LIST_MAX of them, each 1 or more); nthreads[0] is the
 *     number a parallel region without num_threads asks for.
 *   run_sched: run-sched-var, a ZOMP_SCHED_* kind (static, dynamic,
 *     guided or auto) or-ed with ZOMP_SCHED_MONOTONIC when the monotonic
 *     modifier was given; never ZOMP_SCHED_RUNTIME.  Default static.
 *   run_chunk: the chunk of run-sched-var, 0 for the default chunk.
 *   dyn: dyn-var, 0 or 1.  Default 0.
 *   level: levels-var, the enclosing parallel regions (0 outside).
 *   active_level: active-levels-var, the enclosing parallel regions of
 *     more than one thread.
 *   max_active_levels: max-active-levels-var, 0 to levels_supported.
 *   thread_limit: thread-limit-var, 1 or more.  Default
 *     ZOMP_THREAD_LIMIT_DEFAULT.
 *   default_device: default-device-var (OMP_DEFAULT_DEVICE), default 0.
 *   def_allocator: def-allocator-var, an omp_allocator_handle_t value,
 *     default omp_default_mem_alloc (1).
 *   bind: bind-var, an omp_proc_bind_t value; kept, never used (no
 *     affinity).  Default omp_proc_bind_false (0).
 */
struct zomp_task_icv {
	int32_t nthreads[ZOMP_NTHREADS_LIST_MAX];
	uint32_t nthreads_count;
	uint32_t run_sched;
	uint64_t run_chunk;
	int dyn;
	int32_t level;
	int32_t active_level;
	int32_t max_active_levels;
	int32_t thread_limit;
	int32_t default_device;
	int32_t def_allocator;
	uint32_t bind;
};

/*
 * The ICVs of global and device scope, and the initial data environment
 * the environment variables describe.
 *
 * One instance (zomp_global) per process, written once by zomp_icv_init
 * under pthread_once and only read afterwards, so it needs no lock.
 *   stacksize: stacksize-var in bytes for the worker threads; 0 means the
 *     C library's default thread stack.
 *   wait_policy: wait-policy-var, enum zomp_wait_policy.
 *   spin_limit: the polls before blocking, ZOMP_SPIN_* of wait_policy.
 *   display_env: enum zomp_display_env of OMP_DISPLAY_ENV.
 *   display_affinity: display-affinity-var, 0 or 1 (kept; the runtime has
 *     no affinity to display at a team's start).
 *   affinity_format: the initial affinity-format-var, NUL-terminated.
 *   num_procs: processors online at the start, 1 or more.
 *   levels_supported: the nested active parallel regions the runtime
 *     builds (the value zomp_icv_init was given), 1 to
 *     ZOMP_LEVELS_SUPPORTED_MAX.
 *   max_task_priority: max-task-priority-var, 0 or more.
 *   nteams: nteams-var (OMP_NUM_TEAMS), 0 when unset.
 *   teams_thread_limit: teams-thread-limit-var, 0 when unset.
 *   initial: the ICVs of the initial task of every contention group, from
 *     the environment; zomp_icv_initial_task copies it.
 */
struct zomp_global_icv {
	size_t stacksize;
	uint32_t wait_policy;
	uint32_t spin_limit;
	int display_env;
	int display_affinity;
	char affinity_format[ZOMP_AFFINITY_FORMAT_MAX];
	int32_t num_procs;
	int32_t levels_supported;
	int32_t max_task_priority;
	int32_t nteams;
	int32_t teams_thread_limit;
	struct zomp_task_icv initial;
};

/*
 * Looks up one environment variable for zomp_icv_load: returns its value
 * (a NUL-terminated string that stays valid during the call) or NULL when
 * it is not set.  arg is the pointer given to zomp_icv_load.
 */
typedef const char *(*zomp_env_lookup)(const char *name, void *arg);

/*
 * The process's global ICVs.
 *
 * Filled by zomp_icv_init exactly once (pthread_once) before any other
 * module reads it; read-only afterwards.  Zero before.
 */
extern struct zomp_global_icv zomp_global;

#ifndef ZOMP_NORETURN
#define ZOMP_NORETURN __attribute__((__noreturn__))
#endif

/*
 * Marks a function body that is not written yet: stops the program with
 * the function's name.  check-skeleton.sh counts the marks left.
 */
#define ZOMP_STUB() zomp_fatal("%s is not implemented", __func__)

/* Says that a function does not use one of its parameters. */
#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/*
 * Fills global with the defaults and the values of the environment
 * variables, and reports how many variables were set but malformed.
 *
 * global: never NULL; every field is written.  lookup: never NULL; arg is
 * passed to it.  num_procs: the processors online (a value below 1 is taken
 * as 1).  levels_supported: the nested active levels the runtime builds,
 * 1 to ZOMP_LEVELS_SUPPORTED_MAX (outside that range it is clamped).
 *
 * Defaults ([OMP52] Table 2.1 and the implementation-defined values of
 * <omp.h>): nthreads {num_procs}, run_sched static with chunk 0, dyn 0,
 * level and active_level 0, thread_limit ZOMP_THREAD_LIMIT_DEFAULT,
 * max_active_levels 1, default_device 0, def_allocator
 * omp_default_mem_alloc, bind false, stacksize 0, wait policy default,
 * display off, affinity format "level %L thread %n of %N pid %P tid %i"
 * (fields of [OMP52] Table 21.2), max_task_priority 0, nteams and
 * teams_thread_limit 0.
 *
 * The variables read, each by the syntax of its section of [OMP52] 21:
 * OMP_DYNAMIC (21.1.1), OMP_NUM_THREADS (21.1.2; a list of at most
 * ZOMP_NTHREADS_LIST_MAX positive numbers), OMP_THREAD_LIMIT (21.1.3),
 * OMP_MAX_ACTIVE_LEVELS (21.1.4; clamped to levels_supported), OMP_NESTED
 * (21.1.5; only when OMP_MAX_ACTIVE_LEVELS is unset: true gives
 * levels_supported, false gives 1), OMP_PLACES and OMP_PROC_BIND (21.1.6,
 * 21.1.7; checked for syntax, bind kept from the first OMP_PROC_BIND
 * element), OMP_SCHEDULE (21.2.1), OMP_STACKSIZE (21.2.2; the default unit
 * is K), OMP_WAIT_POLICY (21.2.3), OMP_DISPLAY_AFFINITY (21.2.4),
 * OMP_AFFINITY_FORMAT (21.2.5; longer than the buffer is malformed),
 * OMP_CANCELLATION (21.2.6; syntax only, cancellation stays off),
 * OMP_DEFAULT_DEVICE (21.2.7; a non-negative number),
 * OMP_TARGET_OFFLOAD (21.2.8; syntax only), OMP_MAX_TASK_PRIORITY,
 * OMP_ALLOCATOR (21.5.1; the name of a predefined allocator, other forms
 * are malformed), OMP_NUM_TEAMS and OMP_TEAMS_THREAD_LIMIT (21.6),
 * OMP_DISPLAY_ENV (21.7).  OMP_TOOL, OMP_TOOL_LIBRARIES,
 * OMP_TOOL_VERBOSE_INIT and OMP_DEBUG are not read (no tool, no debugger
 * interface).  Keywords are matched without regard to case; surrounding
 * blanks are allowed.  The max_active_levels default when
 * OMP_MAX_ACTIVE_LEVELS is unset and OMP_NUM_THREADS has two or more
 * elements is levels_supported ([OMP52] 21.1.2).
 *
 * Errors: a malformed or out-of-range value leaves the default of that
 * variable alone and writes one line "libzomp: ignoring NAME=VALUE: why" to
 * the standard error; the variable counts in the return value.  Values of
 * any length are read without overrun; a number that overflows is
 * malformed.  Always terminates.
 */
int zomp_icv_load(struct zomp_global_icv *global, zomp_env_lookup lookup, void *arg, int32_t num_procs, int32_t levels_supported);

/*
 * Fills zomp_global from the process environment, once.
 *
 * The first call (from any thread) runs zomp_icv_load with getenv and
 * sysconf(_SC_NPROCESSORS_ONLN) under pthread_once, then, when
 * OMP_DISPLAY_ENV asks for it, writes the display of zomp_icv_display to
 * the standard error.  Later calls return at once.  levels_supported: as for
 * zomp_icv_load; only the first call's value is used.  The caller holds no
 * runtime lock (zomp_thr.c calls it from its own one-time setup).
 */
void zomp_icv_init(int32_t levels_supported);

/*
 * Copies the initial task's ICVs (zomp_global.initial) to icv.
 *
 * Precondition: zomp_icv_init has run.  icv: never NULL.
 */
void zomp_icv_initial_task(struct zomp_task_icv *icv);

/*
 * Makes the ICVs of an implicit task of a new team from those of the task
 * that encountered the parallel construct.
 *
 * child, parent: never NULL, may not overlap.  team_size: the actual size
 * of the new team (1 or more).  child becomes a copy of parent with level
 * one higher, active_level one higher when team_size is 2 or more, and
 * nthreads advanced: when parent's list has two or more elements the
 * first is dropped (count one less); a list of one element is kept as it
 * is ([OMP52] 2.4, "How the Per-Data Environment ICVs Work").
 */
void zomp_icv_child(struct zomp_task_icv *child, const struct zomp_task_icv *parent, uint32_t team_size);

/*
 * Writes the OpenMP environment display to out ([OMP52] 18.15 and 21.7).
 *
 * The lines, in order: "OPENMP DISPLAY ENVIRONMENT BEGIN", "  _OPENMP =
 * '200505'", one line "  [host] NAME = 'value'" for each ICV an
 * environment variable sets (OMP_DYNAMIC, OMP_NUM_THREADS,
 * OMP_THREAD_LIMIT, OMP_MAX_ACTIVE_LEVELS, OMP_SCHEDULE, OMP_STACKSIZE,
 * OMP_WAIT_POLICY, OMP_PROC_BIND, OMP_PLACES, OMP_CANCELLATION,
 * OMP_DEFAULT_DEVICE, OMP_MAX_TASK_PRIORITY, OMP_DISPLAY_AFFINITY,
 * OMP_AFFINITY_FORMAT, OMP_ALLOCATOR, OMP_TARGET_OFFLOAD, OMP_NUM_TEAMS,
 * OMP_TEAMS_THREAD_LIMIT), taking the data-environment values from task;
 * with verbose, the implementation-defined values as "  [host] ZOMP_NAME =
 * 'value'" lines (levels supported, number of processors, spin limit);
 * "OPENMP DISPLAY ENVIRONMENT END".
 * global, task, out: never NULL.
 */
void zomp_icv_display(const struct zomp_global_icv *global, const struct zomp_task_icv *task, int verbose, FILE *out);

/*
 * Writes "libzomp: " and the formatted message and a newline to the
 * standard error, and aborts the process.  Never returns.  It uses no
 * runtime lock, so it may be called with any held.
 */
void zomp_fatal(const char *format, ...) ZOMP_NORETURN __attribute__((__format__(__printf__, 1, 2)));

/*
 * Lets a polling thread give way: called once per poll with the number of
 * polls made so far (0, 1, 2, ...); yields the processor (sched_yield) when
 * iteration + 1 is a multiple of ZOMP_SPIN_YIELD_INTERVAL and does nothing
 * otherwise (C has no portable processor pause hint).
 */
void zomp_spin_hint(uint32_t iteration);

#endif
