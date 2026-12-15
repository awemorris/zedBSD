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
 * The kinds of worksharing region that make a descriptor.
 */
enum zomp_ws_kind {
	ZOMP_WSK_LOOP = 1,
	ZOMP_WSK_SINGLE = 2
};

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
 *   next: dynamic and guided: the first iteration not handed out yet,
 *     0 .. count; moved only by compare-and-swap (relaxed: only the
 *     atomicity of the exchange matters).
 *   ordered_next: the iteration whose ordered region may run next
 *     (release by the one leaving, acquire by the one entering).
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
	_Atomic uint64_t next;
	_Atomic uint64_t ordered_next;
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
 * k and reports 1; otherwise, under the team's ws_mutex, finds the live
 * descriptor of k or takes one from the free list (malloc when empty,
 * zomp_fatal when that fails), initializes it (refs = team size, next and
 * ordered_next 0) and puts it on the live list.  Sets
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
