/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The worksharing constructs of a team: loops and sections, single,
 * ordered and copyprivate.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#include "zomp.h"
#include "zomp_icv.h"
#include "zomp_test.h"
#include "zomp_thr.h"
#include "zomp_ws.h"

/*
 * A 64-bit counter is only used where the target's 64-bit atomic operations
 * are lock-free; a target where the pointer width missed that is stopped
 * here (the compiler's own macro: 2 means always lock-free).
 */
#if !ZOMP_WS_NARROW && defined(__GCC_ATOMIC_LLONG_LOCK_FREE) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
#error "64-bit atomic operations are not always lock-free: the worksharing counters must be 32 bits wide"
#endif

/*
 * The forward declarations of the file's own helpers.
 */
static void ws_lock(pthread_mutex_t *mutex);
static void ws_unlock(pthread_mutex_t *mutex);
static int ws_count_is_wide(uint64_t count);
static void ws_fill(struct zomp_ws *ws, uint64_t seq, uint32_t refs, uint32_t kind, uint32_t schedule, uint64_t count, uint64_t chunk);
static int next_static(struct zomp_thread *thr, uint64_t *begin, uint64_t *end);
static int next_dynamic(struct zomp_ws *ws, uint64_t *begin, uint64_t *end);
static int next_guided(struct zomp_ws *ws, uint32_t threads, uint64_t *begin, uint64_t *end);
static int next_locked(struct zomp_team *team, struct zomp_ws *ws, uint32_t kind, uint64_t *begin, uint64_t *end);

/*
 * Resolves a loop's schedule argument into the kind and the chunk it runs with.
 *
 * Procedure referenced: [OMP52] 11.5.3 (schedule clause: the runtime kind
 * reads run-sched-var, auto is the implementation's choice).
 */
void
zomp_ws_resolve(
	const struct zomp_task_icv *icv,
	uint32_t schedule,
	uint64_t chunk,
	uint32_t *kind,
	uint64_t *chunk_out)
{
	uint32_t base;
	uint32_t ordered;
	uint64_t resolved_chunk;

	/* Keeps the ordered modifier, which decides whether the loop needs a descriptor. */
	ordered = schedule & ZOMP_SCHED_ORDERED;

	/* Takes the kind and the chunk the clause gave. */
	base = schedule & ZOMP_SCHED_KIND_MASK;
	resolved_chunk = chunk;

	/* Replaces the runtime kind by run-sched-var and its chunk. */
	if (base == ZOMP_SCHED_RUNTIME) {
		base = icv->run_sched & ZOMP_SCHED_KIND_MASK;
		resolved_chunk = icv->run_chunk;
	}

	/* Makes auto, and any value that is not a kind, a static schedule without a chunk. */
	if (base != ZOMP_SCHED_STATIC &&
	    base != ZOMP_SCHED_DYNAMIC &&
	    base != ZOMP_SCHED_GUIDED) {
		base = ZOMP_SCHED_STATIC;
		resolved_chunk = 0;
	}

	/* Reports the kind with the ordered modifier and the chunk. */
	*kind = base | ordered;
	*chunk_out = resolved_chunk;
}

/*
 * Computes a thread's block of a static schedule without a chunk.
 *
 * Procedure referenced: [OMP52] 11.5.3 (static: the iterations are divided
 * into contiguous blocks of nearly equal size, the second conforming form
 * of the note).
 */
int
zomp_ws_static_block(
	uint64_t count,
	uint32_t threads,
	uint32_t thread,
	uint64_t *begin,
	uint64_t *end)
{
	uint64_t quotient;
	uint64_t remainder;
	uint64_t first;
	uint64_t size;

	/* Divides the iterations: every thread gets quotient, the first remainder threads one more. */
	quotient = count / threads;
	remainder = count % threads;

	/* Computes the thread's first iteration and its number of iterations; neither exceeds count. */
	if (thread < remainder) {
		first = (uint64_t)thread * quotient + (uint64_t)thread;
		size = quotient + 1;
	} else {
		first = (uint64_t)thread * quotient + remainder;
		size = quotient;
	}

	/* Reports an empty block without writing anything. */
	if (size == 0)
		return 0;

	/* Writes the block. */
	*begin = first;
	*end = first + size;
	return 1;
}

/*
 * Computes a thread's chunk of a round of a static schedule with a chunk.
 *
 * Procedure referenced: [OMP52] 11.5.3 (static with chunk_size: chunks are
 * dealt to the threads in a round-robin fashion in thread number order).
 */
int
zomp_ws_static_chunk(
	uint64_t count,
	uint64_t chunk,
	uint32_t threads,
	uint32_t thread,
	uint64_t round,
	uint64_t *begin,
	uint64_t *end)
{
	uint64_t chunks;
	uint64_t index;
	uint64_t first;
	uint64_t size;

	/* Counts the chunks, the last of which may be short. */
	chunks = count / chunk;
	if (count % chunk != 0)
		chunks++;

	/* Reports that a thread beyond the last chunk never has one. */
	if ((uint64_t)thread >= chunks)
		return 0;

	/* Reports that the thread has used all its rounds. */
	if (round > (chunks - 1 - (uint64_t)thread) / threads)
		return 0;

	/* Finds the chunk's number; it is below the number of chunks, so nothing below wraps. */
	index = round * threads + thread;
	first = index * chunk;
	size = count - first;
	if (size > chunk)
		size = chunk;

	/* Writes the chunk. */
	*begin = first;
	*end = first + size;
	return 1;
}

/*
 * Reports the size of the next guided chunk.
 *
 * Procedure referenced: the chunk ceil(remaining / threads) of the
 * conforming example in [OMP52] 11.5.3; [PK87] Polychronopoulos and Kuck,
 * "Guided Self-Scheduling", IEEE TC C-36(12) 1987.
 */
uint64_t
zomp_ws_guided_take(
	uint64_t remaining,
	uint32_t threads,
	uint64_t chunk)
{
	uint64_t take;

	/* Takes the remaining iterations divided among the threads, rounded up. */
	take = remaining / threads;
	if (remaining % threads != 0)
		take++;

	/* Never takes less than the chunk (the minimum size) nor more than is left. */
	if (take < chunk)
		take = chunk;
	if (take > remaining)
		take = remaining;

	/* Reports the size. */
	return take;
}

/*
 * Attaches the calling thread to its next worksharing region's descriptor.
 *
 * Procedure referenced: [OMP52] 11 (every thread of a team meets the
 * worksharing regions in the same order); a reference-counted descriptor
 * per region, which is a general technique.
 */
int
zomp_ws_attach(
	struct zomp_thread *thr,
	uint32_t kind,
	uint32_t schedule,
	uint64_t count,
	uint64_t chunk)
{
	struct zomp_team *team;
	struct zomp_ws *ws;
	uint64_t seq;
	uint64_t fixed_chunk;
	int made;

	/* Counts the region: the k-th region the thread meets is sequence number k on every thread. */
	thr->cur.ws_seq++;
	seq = thr->cur.ws_seq;
	team = thr->cur.team;

	/* Makes the chunk 1 or more and at most count (a count of 0 keeps 1), for a loop. */
	fixed_chunk = chunk;
	if (kind == ZOMP_WSK_LOOP) {
		if (fixed_chunk == 0)
			fixed_chunk = 1;
		if (count != 0 && fixed_chunk > count)
			fixed_chunk = count;
	}

	/* A team of one has at most one region alive: it uses the team's own descriptor and no lock. */
	if (team->size == 1) {
		ws_fill(&team->ws_one, seq, 1, kind, schedule, count, fixed_chunk);
		thr->cur.ws_cur = &team->ws_one;
		return 1;
	}

	/* Takes the team's lock; the unlock and lock hand the maker's writes to the threads that find the descriptor. */
	zomp_jitter();
	ws_lock(&team->ws_mutex);

	/* Looks for the descriptor of this sequence number among the live ones. */
	ws = team->ws_live;
	while (ws != NULL) {
		if (ws->seq == seq)
			break;
		ws = ws->link;
	}

	/* Makes the descriptor when this thread is the first to arrive. */
	made = 0;
	if (ws == NULL) {
		/* Reuses a freed descriptor, or allocates one. */
		ws = team->ws_free;
		if (ws != NULL) {
			team->ws_free = ws->link;
		} else {
			ws = malloc(sizeof(*ws));
			if (ws == NULL)
				zomp_fatal("cannot allocate a worksharing descriptor");
		}

		/* Fills it and puts it on the live list. */
		ws_fill(ws, seq, team->size, kind, schedule, count, fixed_chunk);
		ws->link = team->ws_live;
		team->ws_live = ws;
		made = 1;
	}

	/* Releases the team's lock. */
	ws_unlock(&team->ws_mutex);
	zomp_jitter();

	/* Remembers the descriptor for the thread's next, and end. */
	thr->cur.ws_cur = ws;

	/* Reports whether this thread made it. */
	return made;
}

/*
 * Detaches the calling thread from its current worksharing descriptor.
 */
void
zomp_ws_detach(
	struct zomp_thread *thr)
{
	struct zomp_team *team;
	struct zomp_ws *ws;
	struct zomp_ws **link;

	/* Does nothing for a region without a descriptor. */
	ws = thr->cur.ws_cur;
	if (ws == NULL)
		return;

	/* A team of one owns its descriptor for good: nothing to give back. */
	team = thr->cur.team;
	if (team->size == 1) {
		thr->cur.ws_cur = NULL;
		return;
	}

	/* Takes the team's lock. */
	ws_lock(&team->ws_mutex);

	/* Gives up the thread's reference; the last one moves the descriptor from the live list to the free list. */
	ws->refs--;
	if (ws->refs == 0) {
		link = &team->ws_live;
		while (*link != ws)
			link = &(*link)->link;
		*link = ws->link;
		ws->link = team->ws_free;
		team->ws_free = ws;
	}

	/* Releases the team's lock. */
	ws_unlock(&team->ws_mutex);

	/* The thread no longer has a current descriptor. */
	thr->cur.ws_cur = NULL;
}

/*
 * Starts a worksharing loop on the current team.
 *
 * Procedure referenced: [OMP52] 11.5 (worksharing-loop construct), 11.5.3
 * (schedule clause).
 */
void
__zomp_ws_loop(
	uint64_t count,
	uint32_t schedule,
	uint64_t chunk)
{
	struct zomp_thread *thr;
	uint32_t kind;
	uint64_t resolved_chunk;
	uint32_t base;

	/* Finds the calling thread and resolves the schedule. */
	thr = zomp_self_get();
	zomp_ws_resolve(&thr->cur.icv, schedule, chunk, &kind, &resolved_chunk);
	base = kind & ZOMP_SCHED_KIND_MASK;

	/* Starts the thread's own loop state; the static schedules use it, the others ignore it. */
	thr->cur.ws_kind = base;
	thr->cur.ws_count = count;
	thr->cur.ws_chunk = resolved_chunk;
	thr->cur.static_next = 0;
	thr->cur.static_done = 0;

	/* A static loop without ordered needs no shared state: it only counts the region. */
	if (base == ZOMP_SCHED_STATIC && (kind & ZOMP_SCHED_ORDERED) == 0) {
		thr->cur.ws_seq++;
		thr->cur.ws_cur = NULL;
		return;
	}

	/* The other loops share a descriptor with the rest of the team. */
	zomp_ws_attach(thr, ZOMP_WSK_LOOP, kind, count, resolved_chunk);
}

/*
 * Hands the calling thread its next chunk of the current loop.
 *
 * Procedure referenced: [OMP52] 11.5.3 (schedule clause).
 */
int
__zomp_ws_next(
	uint64_t *begin,
	uint64_t *end)
{
	struct zomp_thread *thr;
	struct zomp_ws *ws;

	/* Finds the calling thread and its descriptor, if the loop has one. */
	thr = zomp_self_get();
	ws = thr->cur.ws_cur;

	/* Hands out the next chunk by the loop's kind; a descriptor whose count does not fit a counter is counted under the team's lock. */
	if (thr->cur.ws_kind == ZOMP_SCHED_DYNAMIC && ws != NULL) {
		if (ws->wide != 0)
			return next_locked(thr->cur.team, ws, ZOMP_SCHED_DYNAMIC, begin, end);
		return next_dynamic(ws, begin, end);
	}
	if (thr->cur.ws_kind == ZOMP_SCHED_GUIDED && ws != NULL) {
		if (ws->wide != 0)
			return next_locked(thr->cur.team, ws, ZOMP_SCHED_GUIDED, begin, end);
		return next_guided(ws, thr->cur.team->size, begin, end);
	}
	if (thr->cur.ws_kind == ZOMP_SCHED_STATIC)
		return next_static(thr, begin, end);

	/* There is no loop running: nothing to hand out. */
	return 0;
}

/*
 * Starts a single construct and elects the thread that runs it.
 *
 * Procedure referenced: [OMP52] 11.1 (single construct).
 */
int32_t
__zomp_ws_single(void)
{
	struct zomp_thread *thr;
	int made;

	/* Attaches to the construct's descriptor; exactly one thread makes it, under the team's lock. */
	thr = zomp_self_get();
	made = zomp_ws_attach(thr, ZOMP_WSK_SINGLE, 0, 0, 0);

	/* The thread that made the descriptor runs the block. */
	if (made != 0)
		return 1;
	return 0;
}

/*
 * Ends the current worksharing construct.
 *
 * Procedure referenced: [OMP52] 11 (the implicit barrier at the end of a
 * worksharing construct), 15.6 (nowait clause).
 */
void
__zomp_ws_end(
	uint32_t flags)
{
	struct zomp_thread *thr;

	/* Gives up the construct's descriptor and forgets the loop. */
	thr = zomp_self_get();
	zomp_ws_detach(thr);
	thr->cur.ws_kind = 0;

	/* Waits for the whole team unless the construct has nowait. */
	if ((flags & ZOMP_WS_NOWAIT) == 0)
		zomp_barrier_wait(&thr->cur.team->barrier, &thr->cur.local_sense, zomp_global.spin_limit);
}

/*
 * Waits for an iteration's turn to run its ordered region.
 */
void
__zomp_ordered_enter(
	uint64_t i)
{
	UNUSED_PARAMETER(i);

	ZOMP_STUB();
}

/*
 * Lets the iteration after i run its ordered region.
 */
void
__zomp_ordered_exit(
	uint64_t i)
{
	UNUSED_PARAMETER(i);

	ZOMP_STUB();
}

/*
 * Passes an iteration that did not run its ordered region.
 */
void
__zomp_ordered_skip(
	uint64_t i)
{
	UNUSED_PARAMETER(i);

	ZOMP_STUB();
}

/*
 * Broadcasts the copyprivate data of a single construct.
 */
void *
__zomp_copyprivate(
	void *own,
	int32_t executed)
{
	UNUSED_PARAMETER(own);
	UNUSED_PARAMETER(executed);

	ZOMP_STUB();
}

/*
 * Takes a mutex, stopping the program on failure.
 */
static void
ws_lock(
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
ws_unlock(
	pthread_mutex_t *mutex)
{
	int error;

	/* Releases the mutex; a failure means the runtime's state is corrupt. */
	error = pthread_mutex_unlock(mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock failed: %d", error);
}

/*
 * Reports whether a loop's count is too large for a descriptor's counters.
 *
 * Values referenced: [OMP52] 4.4.2 (the iteration count of a loop over a
 * long long may exceed 2^32 - 1).
 */
static int
ws_count_is_wide(
	uint64_t count)
{
#if ZOMP_WS_NARROW
	/* Reports that the count does not fit a 32-bit counter. */
	return count > ZOMP_WS_WORD_MAX;
#else
	/* A 64-bit counter holds every count; no comparison is possible (the type's range), so none is made. */
	UNUSED_PARAMETER(count);
	return 0;
#endif
}

/*
 * Writes the fields of a descriptor that a thread has just taken or made.
 */
static void
ws_fill(
	struct zomp_ws *ws,
	uint64_t seq,
	uint32_t refs,
	uint32_t kind,
	uint32_t schedule,
	uint64_t count,
	uint64_t chunk)
{
	/* Writes the plain fields; the lock of the team (or the team of one's single thread) orders them for the readers. */
	ws->seq = seq;
	ws->refs = refs;
	ws->kind = kind;
	ws->schedule = schedule;
	ws->count = count;
	ws->chunk = chunk;
	ws->link = NULL;

	/* Records whether the loop counts in the wide fields. */
	ws->wide = (uint32_t)ws_count_is_wide(count);

	/* Starts the shared counters at the first iteration; a reused descriptor is reset in full. */
	atomic_store_explicit(&ws->next, 0, memory_order_relaxed);
	atomic_store_explicit(&ws->ordered_next, 0, memory_order_relaxed);
	ws->next_wide = 0;
	ws->ordered_wide = 0;
}

/*
 * Hands out the next chunk of a static schedule, which needs no shared state.
 */
static int
next_static(
	struct zomp_thread *thr,
	uint64_t *begin,
	uint64_t *end)
{
	struct zomp_team *team;
	int found;

	/* Finds the team's size and the thread's number. */
	team = thr->cur.team;

	/* Without a chunk the thread has one block, handed out once. */
	if (thr->cur.ws_chunk == 0) {
		if (thr->cur.static_done != 0)
			return 0;
		thr->cur.static_done = 1;
		return zomp_ws_static_block(thr->cur.ws_count, team->size, (uint32_t)thr->cur.num, begin, end);
	}

	/* With a chunk the thread takes its chunks in rounds. */
	found = zomp_ws_static_chunk(thr->cur.ws_count, thr->cur.ws_chunk, team->size, (uint32_t)thr->cur.num, thr->cur.static_next, begin, end);
	if (found != 0)
		thr->cur.static_next++;
	return found;
}

/*
 * Hands out the next chunk of a dynamic schedule.
 *
 * The counter only needs the atomicity of the exchange; the iterations'
 * own data is ordered by the construct's barrier or by the program.
 */
static int
next_dynamic(
	struct zomp_ws *ws,
	uint64_t *begin,
	uint64_t *end)
{
	zomp_ws_word old;
	uint64_t take;

	/* Takes a chunk from the shared counter by compare-and-swap. */
	old = atomic_load_explicit(&ws->next, memory_order_relaxed);
	for (;;) {
		/* Reports that nothing is left. */
		if (old >= ws->count)
			return 0;

		/* Takes the chunk, the last one short. */
		take = ws->count - old;
		if (take > ws->chunk)
			take = ws->chunk;
		zomp_jitter();

		/* Claims the chunk; on failure old holds the counter's new value and the loop looks again. */
		if (atomic_compare_exchange_weak_explicit(&ws->next, &old, (zomp_ws_word)(old + take), memory_order_relaxed, memory_order_relaxed)) {
			*begin = old;
			*end = (uint64_t)old + take;
			return 1;
		}
	}
}

/*
 * Hands out the next chunk of a guided schedule.
 */
static int
next_guided(
	struct zomp_ws *ws,
	uint32_t threads,
	uint64_t *begin,
	uint64_t *end)
{
	zomp_ws_word old;
	uint64_t take;

	/* Takes a chunk from the shared counter by compare-and-swap. */
	old = atomic_load_explicit(&ws->next, memory_order_relaxed);
	for (;;) {
		/* Reports that nothing is left. */
		if (old >= ws->count)
			return 0;

		/* Sizes the chunk by what is left. */
		take = zomp_ws_guided_take(ws->count - old, threads, ws->chunk);
		zomp_jitter();

		/* Claims the chunk; on failure old holds the counter's new value and the loop looks again. */
		if (atomic_compare_exchange_weak_explicit(&ws->next, &old, (zomp_ws_word)(old + take), memory_order_relaxed, memory_order_relaxed)) {
			*begin = old;
			*end = (uint64_t)old + take;
			return 1;
		}
	}
}

/*
 * Hands out the next chunk of a dynamic or guided schedule whose count does
 * not fit a counter: the plain 64-bit counter moves under the team's lock.
 *
 * A team of one has no lock (its mutex is not initialized) and one thread,
 * so it counts without one.
 *
 * Procedure referenced: self-scheduling under a lock, the oldest form of
 * [KW85] Kruskal and Weiss, IEEE TSE 11(10) 1985.
 */
static int
next_locked(
	struct zomp_team *team,
	struct zomp_ws *ws,
	uint32_t kind,
	uint64_t *begin,
	uint64_t *end)
{
	uint64_t old;
	uint64_t take;

	/* Takes the team's lock; a team of two or more always has its mutexes ready. */
	if (team->size > 1) {
		if (team->sync_ready == 0)
			zomp_fatal("worksharing lock taken before the team's mutexes are ready");
		zomp_jitter();
		ws_lock(&team->ws_mutex);
	}

	/* Reports that nothing is left. */
	old = ws->next_wide;
	if (old >= ws->count) {
		if (team->size > 1)
			ws_unlock(&team->ws_mutex);
		return 0;
	}

	/* Sizes the chunk by the kind. */
	if (kind == ZOMP_SCHED_GUIDED) {
		take = zomp_ws_guided_take(ws->count - old, team->size, ws->chunk);
	} else {
		take = ws->count - old;
		if (take > ws->chunk)
			take = ws->chunk;
	}

	/* Claims the chunk and releases the lock. */
	ws->next_wide = old + take;
	if (team->size > 1) {
		ws_unlock(&team->ws_mutex);
		zomp_jitter();
	}

	/* Reports the chunk. */
	*begin = old;
	*end = old + take;
	return 1;
}
