/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The binary interface between the C compiler and the OpenMP runtime
 * libzomp, version 1.
 *
 * The compiler turns each OpenMP construct into calls of the __zomp_*
 * entries below; nothing else of the runtime is visible to generated code.
 * The interface is frozen: an entry, an argument, a flag value or a size
 * never changes.  A change makes version 2 with a new mark
 * (__zomp_abi_v2) and keeps every version 1 entry and the old mark.  New
 * entries may be added to version 1 (the tasking entries will be).
 *
 * The integer widths are the same on every target.  Iterations are
 * normalized by the compiler to a count of logical iterations 0 .. count-1
 * (an unsigned 64-bit number), so there is one loop interface for every
 * index type and for the Fortran DO loop.
 *
 * This header is read by the runtime, by the compiler's tests (the host
 * tool that runs compiled tests against the runtime) and by nothing that
 * is installed: it does not go to /usr/include.  It reads in C89 and later
 * with <stdint.h> only.
 *
 * Every entry except __zomp_fork binds to the calling thread's current
 * team: a thread outside every parallel region is the only thread of a
 * team of one (its initial team), where every entry is well defined
 * (worksharing gives everything to it, a barrier returns at once).
 */

#ifndef ZOMP_ZOMP_H
#define ZOMP_ZOMP_H

#include <stdint.h>

/*
 * Flags of __zomp_fork.
 *
 * ZOMP_FORK_SERIAL: the if clause of the parallel construct evaluated to
 * false; the region runs on a team of one.
 * Bits 8 to 11 carry the proc_bind clause: 0 no clause, otherwise the
 * omp_proc_bind_t value of the policy (2 primary, 3 close, 4 spread).  The
 * runtime accepts and ignores it (thread affinity is not supported).
 * Other bits are 0; the runtime ignores them.
 */
#define ZOMP_FORK_SERIAL 0x1u
#define ZOMP_FORK_PROC_BIND_SHIFT 8
#define ZOMP_FORK_PROC_BIND_MASK 0xf00u

/*
 * The schedule argument of __zomp_ws_loop.
 *
 * The low 8 bits are the kind; the modifiers are or-ed in.  The kind
 * values are those of omp_sched_t for static, dynamic, guided and auto
 * ([OMP52] 18.2.11), and ZOMP_SCHED_RUNTIME takes the kind and the chunk
 * from run-sched-var.
 *
 * Values referenced: [OMP52] 11.5.3 (schedule clause).
 */
#define ZOMP_SCHED_STATIC 1u
#define ZOMP_SCHED_DYNAMIC 2u
#define ZOMP_SCHED_GUIDED 3u
#define ZOMP_SCHED_AUTO 4u
#define ZOMP_SCHED_RUNTIME 5u
#define ZOMP_SCHED_KIND_MASK 0xffu
#define ZOMP_SCHED_MONOTONIC 0x100u
#define ZOMP_SCHED_NONMONOTONIC 0x200u
#define ZOMP_SCHED_ORDERED 0x400u

/*
 * Flags of __zomp_ws_end.
 *
 * ZOMP_WS_NOWAIT: the construct had a nowait clause; no barrier at the
 * end.  Other bits are 0.
 */
#define ZOMP_WS_NOWAIT 0x1u

/*
 * The body of a parallel region, as the compiler outlines it.
 *
 * ctx is the pointer the encountering thread passed to __zomp_fork (the
 * shared environment of the region); thread_num is the calling thread's
 * number in the new team, 0 for the primary thread.  Passing the number
 * lets the body read it without the runtime's thread-local data.
 */
typedef void (*zomp_body_fn)(void *ctx, int32_t thread_num);

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Runs a parallel region: forms a team, calls body(ctx, n) on each of its
 * threads with n = 0 .. size-1, and returns when every thread's call has
 * returned.
 *
 * body: never NULL.  ctx: passed through untouched (may be NULL).
 * num_threads: the value of the num_threads clause (1 or more), or 0 when
 * there is no clause (nthreads-var decides).  A negative value is treated
 * as 0.  flags: ZOMP_FORK_SERIAL and the proc_bind bits above.
 * The team size follows [OMP52] 10.1.1 (Algorithm 2.1): 1 when the if
 * clause is false or the active levels are at max-active-levels-var;
 * otherwise the requested number, bounded by the threads that
 * thread-limit-var leaves free and, when dyn-var is true, by the idle
 * processors.  The calling thread is thread 0; it switches to the new team
 * for the duration of the call and returns to its previous team after.
 * When worker threads cannot be created: with dyn-var true the team is as
 * large as the threads that could be created; with dyn-var false the
 * program stops with one line on the standard error (no body runs).
 * Every write of every thread before its body returns is visible to the
 * calling thread after the return ([OMP52] 15.8.6, the implicit barrier at
 * the end of the region).
 * The ICVs of each implicit task are copied from the calling task, with
 * the nesting levels raised and nthreads-var advanced ([OMP52] 2.4).
 *
 * Procedure referenced: [OMP52] 10.1 (parallel construct), 10.1.1.
 */
void __zomp_fork(zomp_body_fn body, void *ctx, int32_t num_threads, uint32_t flags);

/*
 * Reports the calling thread's number in its current team, the value of
 * omp_get_thread_num() ([OMP52] 18.2.4).
 */
int32_t __zomp_thread_num(void);

/*
 * Reports the size of the calling thread's current team, the value of
 * omp_get_num_threads() ([OMP52] 18.2.2).
 */
int32_t __zomp_team_size(void);

/*
 * Waits until every thread of the current team has called it (an explicit
 * barrier).  The writes of every thread before its call are visible to
 * every thread after the return ([OMP52] 15.3.1, 15.8.6).  Every thread of
 * the team calls it the same number of times between two worksharing
 * constructs ([OMP52] 15.3.1 restrictions); the runtime does not check.
 */
void __zomp_barrier(void);

/*
 * Starts a worksharing loop (or a sections construct) of count logical
 * iterations 0 .. count-1 on the current team.
 *
 * count: any value, 0 included (the loop then hands out nothing).
 * schedule: ZOMP_SCHED_* kind with modifiers; ZOMP_SCHED_RUNTIME reads
 * run-sched-var, ZOMP_SCHED_AUTO is static without a chunk.  An unknown
 * kind is treated as static.  chunk: the chunk size of the schedule
 * clause, 0 when the clause gives none (then static divides the count in
 * equal parts and the others use 1).
 * Every thread of the team calls it, in the same order relative to the
 * other worksharing entries ([OMP52] 11), with the same arguments; then
 * calls __zomp_ws_next until it reports 0, then __zomp_ws_end.  A sections
 * construct is a dynamic loop of chunk 1 over its sections.
 *
 * Procedure referenced: [OMP52] 11.5 (worksharing-loop), 11.5.3 (schedule).
 */
void __zomp_ws_loop(uint64_t count, uint32_t schedule, uint64_t chunk);

/*
 * Hands the calling thread its next chunk of the current worksharing loop.
 *
 * Writes the half-open interval [*begin, *end) of logical iterations and
 * reports 1, or reports 0 (writing nothing) when the thread has no more.
 * begin, end: never NULL.  Every iteration 0 .. count-1 is handed out
 * exactly once over all threads; each thread receives its chunks in
 * increasing order (the monotonic modifier holds for every schedule).
 *
 * Procedure referenced: [OMP52] 11.5.3.
 */
int __zomp_ws_next(uint64_t *begin, uint64_t *end);

/*
 * Starts a single construct on the current team and reports 1 to exactly
 * one of its threads (which then runs the structured block), 0 to the
 * others.  Every thread then calls __zomp_ws_end.
 *
 * Procedure referenced: [OMP52] 11.1 (single construct).
 */
int32_t __zomp_ws_single(void);

/*
 * Ends the current worksharing loop, sections or single construct of the
 * calling thread, and waits at the team's barrier unless flags has
 * ZOMP_WS_NOWAIT.
 *
 * Procedure referenced: [OMP52] 11 (implicit barrier at the end), 15.6 (nowait).
 */
void __zomp_ws_end(uint32_t flags);

/*
 * The ordered construct inside a loop started with ZOMP_SCHED_ORDERED.
 *
 * __zomp_ordered_enter(i) waits until every iteration before i has passed
 * its ordered region (or skipped it); __zomp_ordered_exit(i) lets
 * iteration i + 1 in.  __zomp_ordered_skip(i) is called at the end of an
 * iteration that did not run the ordered region: it waits like enter and
 * lets the next iteration in.  i is the logical iteration number.
 *
 * Procedure referenced: [OMP52] 15.10.2 (ordered construct, block form).
 */
void __zomp_ordered_enter(uint64_t i);
void __zomp_ordered_exit(uint64_t i);
void __zomp_ordered_skip(uint64_t i);

/*
 * Broadcasts the copyprivate data of a single construct.
 *
 * Every thread of the team calls it after the single's structured block
 * (the single is ended with ZOMP_WS_NOWAIT first): the thread that ran the
 * block passes executed 1 and own, the address of its data; the others
 * pass executed 0.  Reports own of the thread that ran the block to every
 * thread.  After copying from it every thread calls __zomp_barrier, so the
 * data stays alive until all have copied.  The address passes through the
 * current team, not through the single (which has ended): the barrier
 * inside the call and the caller's barrier after the copy keep the next
 * copyprivate of the team from overwriting it early.  A team of one works
 * the same way.
 *
 * Procedure referenced: [OMP52] 5.7.2 (copyprivate clause).
 */
void *__zomp_copyprivate(void *own, int32_t executed);

/*
 * Enters and leaves a critical construct.
 *
 * cache: the address of a pointer-sized object the compiler places once
 * per translation unit and name, initialized to 0; the runtime keeps in it
 * the lock of the name.  name: the critical's name as a NUL-terminated
 * string, or NULL for the unnamed critical.  Two criticals of the same name
 * exclude each other in the whole program (shared objects included); the
 * unnamed critical is one lock of its own (not the name "unnamed").
 * __zomp_critical_exit is called with the same cache by the thread that
 * entered.
 *
 * Procedure referenced: [OMP52] 15.2 (critical construct).
 */
void __zomp_critical_enter(void **cache, const char *name);
void __zomp_critical_exit(void **cache);

/*
 * Enters and leaves the reduction lock of the current team, under which
 * each thread combines its private reduction values into the original
 * variables.
 *
 * Procedure referenced: [OMP52] 5.5.8.
 */
void __zomp_reduce_enter(void);
void __zomp_reduce_exit(void);

/*
 * Enters and leaves the process-wide lock that makes an atomic construct
 * atomic when the target has no lock-free instruction for its type (long
 * double, complex types).
 *
 * Procedure referenced: [OMP52] 15.8.4.
 */
void __zomp_atomic_enter(void);
void __zomp_atomic_exit(void);

/*
 * The mark of version 1 of this interface.
 *
 * Every object the compiler makes with OpenMP constructs refers to it, so
 * that a program linked without the runtime, or with a runtime of another
 * version, fails at the link.  Its contents are the string "zomp abi 1".
 */
extern const char __zomp_abi_v1[];

#ifdef __cplusplus
}
#endif

#endif
