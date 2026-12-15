/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Worksharing: the loop, sections, single, ordered and copyprivate
 * constructs of a team.
 *
 * Every thread of a team meets the team's worksharing regions in the same
 * order ([OMP52] 11), so each thread counts the regions it has met
 * (ws_seq of its current state) and the k-th region is "sequence number k"
 * on every thread.  With nowait one thread may enter region k + 1 while
 * another is still in k, so the shared state of each region is an object of
 * its own, a descriptor, kept on the team's list by sequence number: the
 * first thread to arrive makes it, the last to leave takes it off (a
 * reference count).  There is no fixed limit on the regions alive at once.
 * A static loop without ordered needs no shared state and makes no
 * descriptor (the sequence number is still counted).  The copyprivate
 * data of a single passes through the team (struct zomp_team), not
 * through the single's descriptor, which may be gone by then.
 */

#ifndef ZOMP_ZOMP_WS_H
#define ZOMP_ZOMP_WS_H

#include <stdatomic.h>
#include <stdint.h>

#include "zomp_icv.h"

struct zomp_thread;

/*
 * The width of a descriptor's shared counters (next, ordered_next): the
 * width of a pointer.
 *
 * A target whose pointers are 64 bits wide does 64-bit atomic operations
 * with its own instructions.  A 32-bit target does not: there a 64-bit
 * atomic operation becomes a call into the C library, on some targets a
 * system call under one lock of the whole system.  So on a 32-bit target
 * the counters are 32 bits wide, and a loop whose count does not fit (more
 * than 2^32 - 1 iterations, which a loop over a long long can have) counts
 * in the plain 64-bit fields next_wide and ordered_wide under the team's
 * ws_mutex instead.
 *
 * ZOMP_WS_NARROW is 1 for 32-bit counters.  A test build (ZOMP_TEST) that
 * also defines ZOMP_TEST_WS_NARROW gets the 32-bit counters on a 64-bit
 * host, to try that way; a release build never reads ZOMP_TEST_WS_NARROW.
 * Every object of one build must see the same value (the layout of struct
 * zomp_ws depends on it).  The pointer width decides, not
 * ATOMIC_LLONG_LOCK_FREE, which a compiler may report as 2 for 8 bytes on
 * a 32-bit target although it calls the C library for them.
 *
 * ZOMP_WS_WORD_MAX is the largest value of one counter.
 *
 * Values referenced: [OMP52] 4.4.2 (the iteration count is computed in the
 * type of the loop's variable; the collapsed count in a type at least as
 * wide).
 */
#if UINTPTR_MAX > 0xffffffffu && !(defined(ZOMP_TEST) && defined(ZOMP_TEST_WS_NARROW))
#define ZOMP_WS_NARROW 0
#define ZOMP_WS_WORD_MAX UINT64_MAX
#else
#define ZOMP_WS_NARROW 1
#define ZOMP_WS_WORD_MAX UINT32_MAX
#endif

/*
 * The kinds of worksharing region that make a descriptor.
 */
enum zomp_ws_kind {
	ZOMP_WSK_LOOP = 1,
	ZOMP_WSK_SINGLE = 2
};

/*
 * One shared counter of a descriptor: an iteration number of the width the
 * target's atomic operations take (ZOMP_WS_NARROW).
 */
#if ZOMP_WS_NARROW
typedef uint32_t zomp_ws_word;
#else
typedef uint64_t zomp_ws_word;
#endif

/*
 * The shared state of one worksharing region of a team.
 *
 * Made (or taken from the team's free list) by the first thread that
 * attaches to sequence number seq, under the team's ws_mutex; put back on
 * the free list by the last thread that detaches.  Descriptors are never
 * freed while the team object lives (the process's lifetime); a team of one
 * uses the descriptor inside its team object instead (ws_one).
 *   seq: the sequence number of the region (1, 2, ...), under ws_mutex.
 *   refs: threads of the team that have attached and not detached yet,
 *     under ws_mutex; starts at the team's size.
 *   kind: enum zomp_ws_kind.
 *   schedule: the resolved ZOMP_SCHED_* kind (runtime and auto replaced),
 *     with ZOMP_SCHED_ORDERED kept when given.
 *   count: the loop's iteration count.
 *   chunk: the chunk, 1 or more and at most count (when count > 0).
 *   next: dynamic and guided, when wide is 0: the first iteration not
 *     handed out yet, 0 .. count; moved only by compare-and-swap (relaxed:
 *     only the atomicity of the exchange matters).
 *   ordered_next: when wide is 0, the iteration whose ordered region may run
 *     next (release by the one leaving, acquire by the one entering).
 *   wide: 1 when count exceeds ZOMP_WS_WORD_MAX (which only a 32-bit counter
 *     allows), 0 otherwise; written by the maker with the other fields.
 *   next_wide, ordered_wide: next and ordered_next of a wide descriptor,
 *     read and written only under the team's ws_mutex; in a team of one
 *     (whose ws_mutex is not initialized) by its one thread without a lock.
 *   link: the next descriptor on the team's live or free list.
 *
 * Procedure referenced: self-scheduling, where each thread takes its next
 * chunk from a shared counter (next): [KW85] Kruskal and Weiss, IEEE TSE
 * 11(10) 1985; [TY86] Tang and Yew, ICPP 1986.
 */
struct zomp_ws {
	uint64_t seq;
	uint32_t refs;
	uint32_t kind;
	uint32_t schedule;
	uint64_t count;
	uint64_t chunk;
	_Atomic zomp_ws_word next;
	_Atomic zomp_ws_word ordered_next;
	uint32_t wide;
	uint64_t next_wide;
	uint64_t ordered_wide;
	struct zomp_ws *link;
};

/*
 * Resolves the schedule argument of __zomp_ws_loop into the kind and the
 * chunk the loop runs with.
 *
 * icv: the calling task's ICVs, never NULL.  schedule, chunk: as given to
 * __zomp_ws_loop.  kind, chunk_out: never NULL.  ZOMP_SCHED_RUNTIME takes
 * run_sched and run_chunk of icv; ZOMP_SCHED_AUTO, and any kind value that
 * is not one of the five, becomes static with chunk 0 ([OMP52] 11.5.3:
 * auto is the implementation's choice).  *kind receives the kind or-ed with
 * ZOMP_SCHED_ORDERED when schedule had it (the monotonic and nonmonotonic
 * modifiers are dropped: every schedule here is monotonic).  *chunk_out
 * receives the chunk, 0 meaning none given.
 */
void zomp_ws_resolve(const struct zomp_task_icv *icv, uint32_t schedule, uint64_t chunk, uint32_t *kind, uint64_t *chunk_out);

/*
 * Computes the one block of a static schedule without a chunk.
 *
 * count: the iterations; threads: the team size p (1 or more); thread:
 * the number t (0 .. p - 1).  With q = count / p and r = count % p, thread
 * t gets q + 1 iterations when t < r and q otherwise, starting at
 * t * q + min(t, r) ([OMP52] 11.5.3, the second conforming form).  Writes
 * [*begin, *end) and reports 1, or reports 0 (writing nothing) when the
 * block is empty.  No intermediate value exceeds count, so nothing wraps
 * even for count = 2^64 - 1.
 */
int zomp_ws_static_block(uint64_t count, uint32_t threads, uint32_t thread, uint64_t *begin, uint64_t *end);

/*
 * Computes the k-th chunk a thread takes under a static schedule with
 * chunk size c (chunks dealt round robin).
 *
 * count: the iterations; chunk: c, 1 or more; threads: p; thread: t;
 * round: k (0, 1, ...).  With nc = ceil(count / c) chunks, the chunk is
 * number s = k * p + t; when t >= nc or k > (nc - 1 - t) / p there is none
 * and 0 is reported.  Otherwise writes begin = s * c and end = begin +
 * min(c, count - begin) and reports 1.  Computed without wrap.
 */
int zomp_ws_static_chunk(uint64_t count, uint64_t chunk, uint32_t threads, uint32_t thread, uint64_t round, uint64_t *begin, uint64_t *end);

/*
 * Reports how many iterations a guided schedule hands out when remaining
 * iterations are left: min(max(ceil(remaining / threads), chunk),
 * remaining).  remaining: 1 or more; threads: 1 or more; chunk: 1 or more.
 *
 * Procedure referenced: the chunk ceil(remaining / threads) of the
 * conforming example in [OMP52] 11.5.3; [PK87] Polychronopoulos and Kuck,
 * IEEE TC C-36(12) 1987.
 */
uint64_t zomp_ws_guided_take(uint64_t remaining, uint32_t threads, uint64_t chunk);

/*
 * Attaches the calling thread to its next worksharing region and reports
 * whether it made the region's descriptor (1) or found it (0).
 *
 * thr: the calling thread, never NULL.  kind: enum zomp_ws_kind.
 * schedule, count, chunk: written into a descriptor that is made (resolved
 * values; chunk 0 becomes 1, a chunk above count becomes count when count
 * is not 0); ignored when the descriptor exists.  Increments
 * thr->cur.ws_seq to k; in a team of one initializes the team's ws_one for
 * k in the same way and reports 1; otherwise, under the team's ws_mutex, finds the live
 * descriptor of k or takes one from the free list (malloc when empty,
 * zomp_fatal when that fails), initializes it (refs = team size, wide from count,
 * next, ordered_next, next_wide and ordered_wide 0) and puts it on the live
 * list.  Sets
 * thr->cur.ws_cur.  The mutex makes the maker's writes visible to every
 * thread that finds the descriptor.
 */
int zomp_ws_attach(struct zomp_thread *thr, uint32_t kind, uint32_t schedule, uint64_t count, uint64_t chunk);

/*
 * Detaches the calling thread from its current descriptor, if it has one.
 *
 * thr: never NULL.  In a team of one only clears thr->cur.ws_cur.
 * Otherwise, under ws_mutex, takes one from refs and, at 0, moves the
 * descriptor from the live list to the free list; then clears ws_cur.
 */
void zomp_ws_detach(struct zomp_thread *thr);

#endif
