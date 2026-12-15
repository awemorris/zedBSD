/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of worksharing (zomp_ws.h and the __zomp_ws_* entries).
 *
 * Cases, each with its expected values derived from the specification or
 * by hand:
 *  1. zomp_ws_resolve against a table of schedule words.
 *  2. zomp_ws_static_block, zomp_ws_static_chunk, zomp_ws_guided_take
 *    against hand-computed tables, then the sum of the intervals over a
 *    team covers [0, count) without overlap for count 2^64 - 1 and 2^32 + 3
 *    with chunks 2^63 and 2^64 - 1.
 *  3. zomp_ws_attach and zomp_ws_detach on a team of one (the team's own
 *    descriptor, the chunk fixed to 1 .. count).
 *  4. Every schedule (static, dynamic, guided, auto, runtime, with the
 *    monotonic, nonmonotonic and ordered modifiers, and kinds that are
 *    none of these) with counts 0, 1, 7, 64, 1000 and 10007, chunks 0, 1,
 *    3 and count + 5, teams 1 to 4: every iteration exactly once, each
 *    thread's chunks in increasing order, and chunks of the shape the
 *    schedule gives (block, round robin, chunk-sized, guided share).
 *  5. Huge counts: the intervals the threads return are collected and
 *    sorted, and they cover [0, count) exactly.
 *  6. 20 nowait constructs in a row (dynamic, guided, single), repeated:
 *    every iteration once, every single once; descriptors go back to the
 *    free list and are reused (the list's length is counted); a thread
 *    that runs ahead of the others makes several descriptors alive at
 *    once; an end without nowait waits for the whole team.
 *  7. 10^4 single constructs, with and without nowait: exactly one thread
 *    each.
 *  8. A mixed chain with static loops: the sequence numbers stay in step,
 *    a static loop makes no descriptor.
 *  9. Worksharing inside a nested serialized region, and the outer
 *    constructs after it.
 * 10. The width of the descriptor's counters (32 bits on a 32-bit target,
 *    or with ZOMP_TEST_WS_NARROW): the field's size; dynamic and guided
 *    loops at the edge of 2^32 - 1 iterations with hand-computed chunk
 *    counts and first chunks; descriptors reused by consecutive loops (their
 *    fields poisoned in between); a static schedule with ordered on a count
 *    that needs the wide counters; many threads taking chunks at once.
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>

#include "../omp.h"
#include "../zomp.h"
#include "../zomp_icv.h"
#include "../zomp_test.h"
#include "../zomp_thr.h"

/*
 * The seconds the watchdog allows the whole program: a hang (a lost
 * wake-up, a descriptor never found) fails as a timeout.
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
 * The most threads of a team of this test, and the slots of the per-thread
 * arrays.
 */
#define SLOTS 8

/*
 * The iterations the mark array of the matrix holds: the largest count.
 */
#define MARKS 10007

/*
 * The most chunks one thread gathers in the huge-count cases.
 */
#define GATHER_MAX 1024

/*
 * The constructs of one nowait chain, the iterations of each loop in it,
 * and the chains run in the chain case.
 */
#define CHAIN 20
#define CHAIN_COUNT 64
#define CHAIN_REPEATS 200

/*
 * The constructs of the run-ahead case.
 */
#define AHEAD 5

/*
 * The single constructs of the single case.
 */
#define SINGLES 10000

/*
 * The constructs of the mixed chain.
 */
#define MIXED 15

/*
 * The repetitions of the nested case, and the iterations of its loops.
 */
#define NEST_REPS 10000
#define NEST_OUTER_COUNT 8
#define NEST_INNER_COUNT 5

/*
 * The matrix's counts and chunk selectors.
 */
#define MATRIX_COUNTS 6
#define MATRIX_CHUNKS 4

/*
 * The largest team size the cases run.
 */
#define TEAMS 4

/*
 * One interval [begin, end) a thread was handed.
 */
struct interval {
	uint64_t begin;
	uint64_t end;
};

/*
 * What one thread gathered from a loop of a huge count.
 */
struct gather {
	struct interval list[GATHER_MAX];
	uint32_t used;
	uint32_t overflow;
};

/*
 * The loop the body of the matrix and of the huge-count case runs.
 */
static uint64_t cfg_count;
static uint32_t cfg_schedule;
static uint64_t cfg_chunk;

/*
 * What the matrix expects of the loop it runs: the kind it resolves to
 * (ZOMP_SCHED_STATIC, ZOMP_SCHED_DYNAMIC or ZOMP_SCHED_GUIDED), the chunk it
 * resolves to (0 none), and the team size.
 */
static uint32_t cfg_kind;
static uint64_t cfg_resolved_chunk;
static uint32_t cfg_teams;

/*
 * The iterations' marks of the matrix: how many threads ran iteration i.
 */
static _Atomic uint32_t marks[MARKS];

/*
 * The faults the bodies find (an interval out of range, chunks out of
 * order, a wrong team size); each body only counts, the main thread checks.
 */
static _Atomic uint32_t body_bad;

/*
 * The team size thread 0 of the latest region reported.
 */
static _Atomic int32_t seen_size;

/*
 * What each thread gathered, by thread number.
 */
static struct gather gathers[SLOTS];

/*
 * The marks of the chains: iteration i of the dynamic or guided loop k, and
 * how many threads ran the single k.
 */
static _Atomic uint32_t chain_marks[CHAIN][CHAIN_COUNT];
static _Atomic uint32_t chain_singles[CHAIN];

/*
 * The run-ahead case: the flag that lets the other threads start, the
 * number of live descriptors thread 0 saw before it did, and what the
 * constructs handed out.
 */
static _Atomic int ahead_go;
static uint32_t ahead_live;
static _Atomic uint32_t ahead_marks[AHEAD][10];
static _Atomic uint32_t ahead_singles[AHEAD];
static _Atomic uint32_t ahead_by_zero;

/*
 * How many times each single of the single case ran.
 */
static _Atomic uint32_t single_counts[SINGLES];

/*
 * The nested case's tallies.
 */
static _Atomic uint32_t nest_outer_marks[NEST_REPS][NEST_OUTER_COUNT];
static _Atomic uint32_t nest_outer_singles[NEST_REPS];
static _Atomic uint32_t nest_inner_iterations;
static _Atomic uint32_t nest_inner_singles;

/*
 * Counts a fault of a body.
 */
static void
body_fault(void)
{
	/* Counts the fault; the main thread checks the count after the join. */
	atomic_fetch_add_explicit(&body_bad, 1, memory_order_relaxed);
}

/*
 * Reports the number of descriptors on a descriptor list.
 */
static uint32_t
list_length(
	const struct zomp_ws *list)
{
	uint32_t length;

	/* Counts the links, stopping at a bound so that a broken list cannot hang the test. */
	length = 0;
	while (list != NULL && length < 1000000) {
		length++;
		list = list->link;
	}

	/* Reports the count. */
	return length;
}

/*
 * Reports the team object the calling thread's regions of the top level use.
 */
static struct zomp_team *
top_team(void)
{
	struct zomp_thread *self;

	/* The team object of the first active level is cached in the primary thread's descriptor. */
	self = zomp_self_get();
	return self->team_cache[1];
}

/*
 * Prints the parameters of a failed case.
 */
static void
show_case(
	const char *name,
	uint32_t schedule,
	uint64_t count,
	uint64_t chunk,
	int teams)
{
	/* Names the case so that the failure can be reproduced. */
	printf("  case %s: schedule 0x%x count %lu chunk %lu teams %d\n", name, (unsigned int)schedule, (unsigned long)count, (unsigned long)chunk, teams);
}

/*
 * Checks that a chunk has the shape the matrix's schedule gives: the
 * thread's block for static without a chunk; chunk-sized pieces dealt round
 * robin for static with a chunk; chunk-sized pieces for dynamic; pieces of
 * at least the chunk and at most the larger of the chunk and an equal share
 * for guided (the last piece of a loop may be shorter).
 */
static void
check_shape(
	uint64_t begin,
	uint64_t end,
	uint64_t count,
	int32_t thread_num)
{
	uint64_t block_begin;
	uint64_t block_end;
	uint64_t chunk;
	uint64_t share;

	/* Without a chunk, static gives each thread its one block. */
	chunk = cfg_resolved_chunk;
	if (cfg_kind == ZOMP_SCHED_STATIC && chunk == 0) {
		if (zomp_ws_static_block(count, cfg_teams, (uint32_t)thread_num, &block_begin, &block_end) == 0 || begin != block_begin || end != block_end)
			body_fault();
		return;
	}

	/* A chunk above the count is the whole count for dynamic and guided. */
	if (cfg_kind != ZOMP_SCHED_STATIC && chunk > count)
		chunk = count;
	if (cfg_kind != ZOMP_SCHED_STATIC && chunk == 0)
		chunk = 1;

	/* Static with a chunk: pieces of that size at multiples of it, the thread's turn by turn. */
	if (cfg_kind == ZOMP_SCHED_STATIC) {
		if (begin % chunk != 0 || (begin / chunk) % cfg_teams != (uint64_t)thread_num)
			body_fault();
		if (end - begin != chunk && end != count)
			body_fault();
		return;
	}

	/* Dynamic: pieces of the chunk's size, the last one shorter. */
	if (cfg_kind == ZOMP_SCHED_DYNAMIC) {
		if (end - begin != chunk && !(end == count && end - begin < chunk))
			body_fault();
		return;
	}

	/* Guided: not below the chunk (unless last) and not above the larger of the chunk and an equal share of the count. */
	share = count / cfg_teams;
	if (count % cfg_teams != 0)
		share++;
	if (end - begin < chunk && end != count)
		body_fault();
	if (end - begin > chunk && end - begin > share)
		body_fault();
}

/*
 * Runs the loop of the matrix on the calling thread of a team: records the
 * marks and checks the interval's range and the order of its chunks.
 */
static void
run_loop_marks(
	uint64_t count,
	uint32_t schedule,
	uint64_t chunk,
	int32_t thread_num)
{
	uint64_t begin;
	uint64_t end;
	uint64_t previous_end;
	uint64_t index;
	int first;

	/* Starts the loop. */
	__zomp_ws_loop(count, schedule, chunk);

	/* Takes chunks until the loop reports none; each chunk must be in range, above the previous one and of the shape the schedule gives. */
	previous_end = 0;
	first = 1;
	while (__zomp_ws_next(&begin, &end) != 0) {
		if (begin >= end || end > count)
			body_fault();
		if (first == 0 && begin < previous_end)
			body_fault();
		check_shape(begin, end, count, thread_num);

		/* Marks the iterations. */
		for (index = begin; index < end && index < MARKS; index++)
			atomic_fetch_add_explicit(&marks[index], 1, memory_order_relaxed);

		previous_end = end;
		first = 0;
	}

	/* A thread that has been told there is no more is told so again. */
	if (__zomp_ws_next(&begin, &end) != 0)
		body_fault();

	/* Ends the loop with its barrier. */
	__zomp_ws_end(0);
}

/*
 * The body of the matrix's regions.
 */
static void
body_matrix(
	void *ctx,
	int32_t thread_num)
{
	UNUSED_PARAMETER(ctx);

	/* Runs the configured loop. */
	run_loop_marks(cfg_count, cfg_schedule, cfg_chunk, thread_num);

	/* Lets thread 0 report the team's size. */
	if (thread_num == 0)
		atomic_store_explicit(&seen_size, __zomp_team_size(), memory_order_relaxed);
}

/*
 * Runs one case of the matrix and checks that every iteration ran exactly
 * once.
 */
static void
run_matrix_case(
	uint32_t schedule,
	uint64_t count,
	uint64_t chunk,
	uint32_t kind,
	uint64_t resolved_chunk,
	int teams,
	const char *name)
{
	uint64_t index;
	uint32_t wrong;

	/* Clears the marks and the fault count. */
	for (index = 0; index < MARKS; index++)
		atomic_store_explicit(&marks[index], 0, memory_order_relaxed);
	atomic_store_explicit(&body_bad, 0, memory_order_relaxed);

	/* Runs the loop on a team. */
	cfg_count = count;
	cfg_schedule = schedule;
	cfg_chunk = chunk;
	cfg_kind = kind;
	cfg_resolved_chunk = resolved_chunk;
	cfg_teams = (uint32_t)teams;
	__zomp_fork(body_matrix, NULL, teams, 0);

	/* Counts the iterations that did not run exactly once. */
	wrong = 0;
	for (index = 0; index < count; index++) {
		if (atomic_load_explicit(&marks[index], memory_order_relaxed) != 1)
			wrong++;
	}

	/* Checks the marks, the bodies' own checks and the team's size. */
	if (wrong != 0 || atomic_load_explicit(&body_bad, memory_order_relaxed) != 0 || atomic_load_explicit(&seen_size, memory_order_relaxed) != teams)
		show_case(name, schedule, count, chunk, teams);
	CHECK_U64(wrong, 0);
	CHECK_U64(atomic_load_explicit(&body_bad, memory_order_relaxed), 0);
	CHECK_I64(atomic_load_explicit(&seen_size, memory_order_relaxed), teams);
}

/*
 * Chooses the chunk of a matrix column: none, 1, 3 or above the count.
 */
static uint64_t
matrix_chunk(
	unsigned int chunk_index,
	uint64_t count)
{
	/* Maps the column to the chunk. */
	if (chunk_index == 0)
		return 0;
	if (chunk_index == 1)
		return 1;
	if (chunk_index == 2)
		return 3;
	return count + 5;
}

/*
 * Case 4: every schedule, count, chunk and team size.
 */
static void
test_matrix(void)
{
	static const uint32_t schedules[] = {
		ZOMP_SCHED_STATIC,
		ZOMP_SCHED_DYNAMIC,
		ZOMP_SCHED_GUIDED,
		ZOMP_SCHED_AUTO,
		ZOMP_SCHED_STATIC | ZOMP_SCHED_MONOTONIC,
		ZOMP_SCHED_DYNAMIC | ZOMP_SCHED_MONOTONIC,
		ZOMP_SCHED_GUIDED | ZOMP_SCHED_MONOTONIC,
		ZOMP_SCHED_DYNAMIC | ZOMP_SCHED_NONMONOTONIC,
		ZOMP_SCHED_GUIDED | ZOMP_SCHED_NONMONOTONIC,
		ZOMP_SCHED_STATIC | ZOMP_SCHED_ORDERED,
		ZOMP_SCHED_DYNAMIC | ZOMP_SCHED_ORDERED,
		ZOMP_SCHED_GUIDED | ZOMP_SCHED_ORDERED,
		0,
		6,
		0xffu
	};
	static const uint32_t run_kinds[] = {
		ZOMP_SCHED_STATIC,
		ZOMP_SCHED_DYNAMIC,
		ZOMP_SCHED_GUIDED,
		ZOMP_SCHED_AUTO,
		ZOMP_SCHED_GUIDED | ZOMP_SCHED_MONOTONIC
	};
	static const uint64_t counts[MATRIX_COUNTS] = { 0, 1, 7, 64, 1000, 10007 };
	struct zomp_thread *self;
	uint32_t saved_sched;
	uint64_t saved_chunk;
	uint64_t count;
	uint64_t chunk;
	uint64_t expected_chunk;
	uint32_t kind;
	unsigned int schedule_index;
	unsigned int count_index;
	unsigned int chunk_index;
	int teams;

	/* Remembers the calling thread's run-sched-var so that the runtime kind can be changed and put back. */
	self = zomp_self_get();
	saved_sched = self->cur.icv.run_sched;
	saved_chunk = self->cur.icv.run_chunk;

	/* Runs every explicit schedule. */
	for (schedule_index = 0; schedule_index < sizeof(schedules) / sizeof(schedules[0]); schedule_index++) {
		for (count_index = 0; count_index < MATRIX_COUNTS; count_index++) {
			count = counts[count_index];
			for (chunk_index = 0; chunk_index < MATRIX_CHUNKS; chunk_index++) {
				chunk = matrix_chunk(chunk_index, count);
				/* Auto and the values that are no kind are static without a chunk. */
				kind = schedules[schedule_index] & ZOMP_SCHED_KIND_MASK;
				expected_chunk = chunk;
				if (kind != ZOMP_SCHED_STATIC && kind != ZOMP_SCHED_DYNAMIC && kind != ZOMP_SCHED_GUIDED) {
					kind = ZOMP_SCHED_STATIC;
					expected_chunk = 0;
				}
				for (teams = 1; teams <= TEAMS; teams++)
					run_matrix_case(schedules[schedule_index], count, chunk, kind, expected_chunk, teams, "explicit");
			}
		}
	}

	/* Runs the runtime schedule with every run-sched-var; the chunk of the clause is ignored. */
	for (schedule_index = 0; schedule_index < sizeof(run_kinds) / sizeof(run_kinds[0]); schedule_index++) {
		for (count_index = 0; count_index < MATRIX_COUNTS; count_index++) {
			count = counts[count_index];
			for (chunk_index = 0; chunk_index < MATRIX_CHUNKS; chunk_index++) {
				chunk = matrix_chunk(chunk_index, count);
				self->cur.icv.run_sched = run_kinds[schedule_index];
				self->cur.icv.run_chunk = chunk;
				kind = run_kinds[schedule_index] & ZOMP_SCHED_KIND_MASK;
				expected_chunk = chunk;
				if (kind == ZOMP_SCHED_AUTO) {
					kind = ZOMP_SCHED_STATIC;
					expected_chunk = 0;
				}
				for (teams = 1; teams <= TEAMS; teams++)
					run_matrix_case(ZOMP_SCHED_RUNTIME, count, 999, kind, expected_chunk, teams, "runtime");
			}
		}
	}

	/* Puts the run-sched-var back. */
	self->cur.icv.run_sched = saved_sched;
	self->cur.icv.run_chunk = saved_chunk;
}

/*
 * Case 1: the schedule word's resolution.
 */
static void
test_resolve(void)
{
	struct zomp_task_icv icv;
	uint32_t kind;
	uint64_t chunk;

	/* Gives the ICVs a run-sched-var of guided, monotonic, chunk 7. */
	memset(&icv, 0, sizeof(icv));
	icv.run_sched = ZOMP_SCHED_GUIDED | ZOMP_SCHED_MONOTONIC;
	icv.run_chunk = 7;

	/* Static, dynamic and guided keep their kind and chunk. */
	zomp_ws_resolve(&icv, ZOMP_SCHED_STATIC, 5, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_STATIC);
	CHECK_U64(chunk, 5);
	zomp_ws_resolve(&icv, ZOMP_SCHED_DYNAMIC | ZOMP_SCHED_NONMONOTONIC, 3, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_DYNAMIC);
	CHECK_U64(chunk, 3);
	zomp_ws_resolve(&icv, ZOMP_SCHED_GUIDED | ZOMP_SCHED_MONOTONIC, 0, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_GUIDED);
	CHECK_U64(chunk, 0);

	/* The ordered modifier is kept. */
	zomp_ws_resolve(&icv, ZOMP_SCHED_GUIDED | ZOMP_SCHED_ORDERED | ZOMP_SCHED_MONOTONIC, 2, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_GUIDED | ZOMP_SCHED_ORDERED);
	CHECK_U64(chunk, 2);

	/* Auto is static without a chunk, whatever chunk came. */
	zomp_ws_resolve(&icv, ZOMP_SCHED_AUTO, 9, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_STATIC);
	CHECK_U64(chunk, 0);
	zomp_ws_resolve(&icv, ZOMP_SCHED_AUTO | ZOMP_SCHED_ORDERED, 9, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_STATIC | ZOMP_SCHED_ORDERED);
	CHECK_U64(chunk, 0);

	/* Runtime takes run-sched-var (the modifier dropped) and its chunk, not the clause's. */
	zomp_ws_resolve(&icv, ZOMP_SCHED_RUNTIME, 99, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_GUIDED);
	CHECK_U64(chunk, 7);
	zomp_ws_resolve(&icv, ZOMP_SCHED_RUNTIME | ZOMP_SCHED_ORDERED, 99, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_GUIDED | ZOMP_SCHED_ORDERED);
	CHECK_U64(chunk, 7);

	/* Runtime with run-sched-var auto is static without a chunk. */
	icv.run_sched = ZOMP_SCHED_AUTO;
	zomp_ws_resolve(&icv, ZOMP_SCHED_RUNTIME, 99, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_STATIC);
	CHECK_U64(chunk, 0);

	/* A value that is not a kind is static without a chunk. */
	zomp_ws_resolve(&icv, 0, 4, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_STATIC);
	CHECK_U64(chunk, 0);
	zomp_ws_resolve(&icv, 6, 4, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_STATIC);
	CHECK_U64(chunk, 0);
	zomp_ws_resolve(&icv, 0xffu | ZOMP_SCHED_ORDERED, 4, &kind, &chunk);
	CHECK_U64(kind, ZOMP_SCHED_STATIC | ZOMP_SCHED_ORDERED);
	CHECK_U64(chunk, 0);
}

/*
 * Sorts intervals by their beginnings (insertion sort; the lists are
 * short).
 */
static void
sort_intervals(
	struct interval *list,
	uint32_t used)
{
	struct interval held;
	uint32_t index;
	uint32_t place;

	/* Moves each interval down to its place among the smaller ones. */
	for (index = 1; index < used; index++) {
		held = list[index];
		place = index;
		while (place > 0 && list[place - 1].begin > held.begin) {
			list[place] = list[place - 1];
			place--;
		}
		list[place] = held;
	}
}

/*
 * Reports whether the intervals, sorted, are non-empty, do not overlap and
 * together are exactly [0, count).
 */
static int
intervals_cover(
	struct interval *list,
	uint32_t used,
	uint64_t count)
{
	uint64_t expected;
	uint32_t index;

	/* Sorts, then walks: each interval must begin where the previous ended. */
	sort_intervals(list, used);
	expected = 0;
	for (index = 0; index < used; index++) {
		if (list[index].begin != expected || list[index].end <= list[index].begin)
			return 0;
		expected = list[index].end;
	}

	/* The last must end at count. */
	if (expected != count)
		return 0;
	return 1;
}

/*
 * The checks of one hand-computed static block.
 */
static void
check_block(
	uint64_t count,
	uint32_t threads,
	uint32_t thread,
	int expected_found,
	uint64_t expected_begin,
	uint64_t expected_end)
{
	uint64_t begin;
	uint64_t end;
	int found;

	/* Asks for the block, with sentinels that show whether an empty block wrote anything. */
	begin = 0xdeadu;
	end = 0xbeefu;
	found = zomp_ws_static_block(count, threads, thread, &begin, &end);
	CHECK_I64(found, expected_found);
	if (expected_found != 0) {
		CHECK_U64(begin, expected_begin);
		CHECK_U64(end, expected_end);
	} else {
		CHECK_U64(begin, 0xdeadu);
		CHECK_U64(end, 0xbeefu);
	}
}

/*
 * The checks of one hand-computed static chunk.
 */
static void
check_chunk(
	uint64_t count,
	uint64_t chunk,
	uint32_t threads,
	uint32_t thread,
	uint64_t round,
	int expected_found,
	uint64_t expected_begin,
	uint64_t expected_end)
{
	uint64_t begin;
	uint64_t end;
	int found;

	/* Asks for the chunk. */
	begin = 0xdeadu;
	end = 0xbeefu;
	found = zomp_ws_static_chunk(count, chunk, threads, thread, round, &begin, &end);
	CHECK_I64(found, expected_found);
	if (expected_found != 0) {
		CHECK_U64(begin, expected_begin);
		CHECK_U64(end, expected_end);
	} else {
		CHECK_U64(begin, 0xdeadu);
		CHECK_U64(end, 0xbeefu);
	}
}

/*
 * Case 2, first half: the hand-computed tables.
 */
static void
test_pure_tables(void)
{
	/* count 10, 4 threads: q = 2, r = 2: [0,3) [3,6) [6,8) [8,10). */
	check_block(10, 4, 0, 1, 0, 3);
	check_block(10, 4, 1, 1, 3, 6);
	check_block(10, 4, 2, 1, 6, 8);
	check_block(10, 4, 3, 1, 8, 10);

	/* count 3, 4 threads: q = 0, r = 3: one each for threads 0 to 2, thread 3 has none. */
	check_block(3, 4, 0, 1, 0, 1);
	check_block(3, 4, 1, 1, 1, 2);
	check_block(3, 4, 2, 1, 2, 3);
	check_block(3, 4, 3, 0, 0, 0);

	/* count 0: nobody has anything. */
	check_block(0, 4, 0, 0, 0, 0);
	check_block(0, 1, 0, 0, 0, 0);

	/* A team of one has everything. */
	check_block(10, 1, 0, 1, 0, 10);

	/* count 10, chunk 3, 2 threads: 4 chunks [0,3) [3,6) [6,9) [9,10); thread 0 has chunks 0 and 2, thread 1 has 1 and 3. */
	check_chunk(10, 3, 2, 0, 0, 1, 0, 3);
	check_chunk(10, 3, 2, 0, 1, 1, 6, 9);
	check_chunk(10, 3, 2, 0, 2, 0, 0, 0);
	check_chunk(10, 3, 2, 1, 0, 1, 3, 6);
	check_chunk(10, 3, 2, 1, 1, 1, 9, 10);
	check_chunk(10, 3, 2, 1, 2, 0, 0, 0);

	/* count 10, chunk 3, 4 threads: 4 chunks, one each, thread 3 gets the short one; nobody has a second. */
	check_chunk(10, 3, 4, 3, 0, 1, 9, 10);
	check_chunk(10, 3, 4, 0, 1, 0, 0, 0);

	/* count 10, chunk 4, 4 threads: 3 chunks, thread 3 has none. */
	check_chunk(10, 4, 4, 2, 0, 1, 8, 10);
	check_chunk(10, 4, 4, 3, 0, 0, 0, 0);

	/* count 0 has no chunk; a chunk above the count is one chunk. */
	check_chunk(0, 3, 2, 0, 0, 0, 0, 0);
	check_chunk(5, 100, 2, 0, 0, 1, 0, 5);
	check_chunk(5, 100, 2, 1, 0, 0, 0, 0);

	/* guided: ceil(remaining / threads), at least the chunk, at most what is left. */
	CHECK_U64(zomp_ws_guided_take(100, 4, 1), 25);
	CHECK_U64(zomp_ws_guided_take(3, 4, 2), 2);
	CHECK_U64(zomp_ws_guided_take(1, 4, 1), 1);
	CHECK_U64(zomp_ws_guided_take(10, 3, 1), 4);
	CHECK_U64(zomp_ws_guided_take(5, 2, 10), 5);
	CHECK_U64(zomp_ws_guided_take(7, 1, 1), 7);
	CHECK_U64(zomp_ws_guided_take(0xffffffffffffffffu, 2, 1), 0x8000000000000000u);
	CHECK_U64(zomp_ws_guided_take(0xffffffffffffffffu, 4, 0xffffffffffffffffu), 0xffffffffffffffffu);
}

/*
 * Case 2, second half: the sum of the intervals of a static or guided
 * schedule covers [0, count) for the large counts, computed without any
 * thread (the pure functions only).
 */
static void
test_pure_cover(void)
{
	static const uint64_t counts[] = { 0xffffffffffffffffu, 0x100000003u, 0x7fffffffffffffffu, 0x8000000000000000u };
	static const uint64_t chunks[] = { 1, 3, 0x80000000u, 0x7fffffffffffffffu, 0x8000000000000000u, 0xffffffffffffffffu };
	static struct interval list[2048];
	uint64_t begin;
	uint64_t end;
	uint64_t position;
	uint64_t take;
	uint64_t round;
	uint64_t count;
	uint64_t chunk;
	uint32_t used;
	uint32_t steps;
	uint32_t threads;
	uint32_t thread;
	unsigned int count_index;
	unsigned int chunk_index;

	/* Runs every count with 2 to 4 threads. */
	for (count_index = 0; count_index < sizeof(counts) / sizeof(counts[0]); count_index++) {
		count = counts[count_index];
		for (threads = 2; threads <= 4; threads++) {
			/* Static without a chunk: each thread's block. */
			used = 0;
			for (thread = 0; thread < threads; thread++) {
				if (zomp_ws_static_block(count, threads, thread, &begin, &end) != 0) {
					list[used].begin = begin;
					list[used].end = end;
					used++;
				}
			}
			CHECK(intervals_cover(list, used, count));

			/* Static with a chunk, for the chunks that make few intervals: every thread's rounds. */
			for (chunk_index = 2; chunk_index < sizeof(chunks) / sizeof(chunks[0]); chunk_index++) {
				chunk = chunks[chunk_index];
				if (count / chunk >= 500)
					continue;
				used = 0;
				for (thread = 0; thread < threads; thread++) {
					for (round = 0; used < 2000; round++) {
						if (zomp_ws_static_chunk(count, chunk, threads, thread, round, &begin, &end) == 0)
							break;
						list[used].begin = begin;
						list[used].end = end;
						used++;
					}
				}
				CHECK(intervals_cover(list, used, count));
			}

			/* Guided with each chunk: follows the counter from 0 to count, each step a take. */
			for (chunk_index = 0; chunk_index < sizeof(chunks) / sizeof(chunks[0]); chunk_index++) {
				chunk = chunks[chunk_index];
				if (chunk > count)
					chunk = count;
				position = 0;
				steps = 0;
				used = 0;
				while (position < count && steps < 2000) {
					take = zomp_ws_guided_take(count - position, threads, chunk);
					if (take == 0 || take > count - position)
						break;
					list[used].begin = position;
					list[used].end = position + take;
					used++;
					position += take;
					steps++;
				}
				CHECK(intervals_cover(list, used, count));
			}
		}
	}
}

/*
 * Case 3: zomp_ws_attach and zomp_ws_detach on a team of one.
 */
static void
test_attach_one(void)
{
	struct zomp_thread *self;
	struct zomp_team *team;
	uint64_t sequence;
	int made;

	/* The main thread is outside every region: its team is its initial team of one. */
	self = zomp_self_get();
	team = self->cur.team;
	CHECK_U64(team->size, 1);
	sequence = self->cur.ws_seq;

	/* A loop of count 10 with chunk 0 gets chunk 1 in the team's own descriptor. */
	made = zomp_ws_attach(self, ZOMP_WSK_LOOP, ZOMP_SCHED_DYNAMIC, 10, 0);
	CHECK_I64(made, 1);
	CHECK_U64(self->cur.ws_seq, sequence + 1);
	CHECK(self->cur.ws_cur == &team->ws_one);
	CHECK_U64(team->ws_one.seq, sequence + 1);
	CHECK_U64(team->ws_one.refs, 1);
	CHECK_U64(team->ws_one.kind, ZOMP_WSK_LOOP);
	CHECK_U64(team->ws_one.schedule, ZOMP_SCHED_DYNAMIC);
	CHECK_U64(team->ws_one.count, 10);
	CHECK_U64(team->ws_one.chunk, 1);
	CHECK_U64(atomic_load(&team->ws_one.next), 0);
	CHECK_U64(atomic_load(&team->ws_one.ordered_next), 0);
	zomp_ws_detach(self);
	CHECK(self->cur.ws_cur == NULL);

	/* A chunk above the count becomes the count. */
	made = zomp_ws_attach(self, ZOMP_WSK_LOOP, ZOMP_SCHED_GUIDED, 10, 20);
	CHECK_I64(made, 1);
	CHECK_U64(self->cur.ws_seq, sequence + 2);
	CHECK_U64(team->ws_one.chunk, 10);
	zomp_ws_detach(self);

	/* A chunk within the count stays; with a count of 0 a chunk given is kept (only chunk 0 becomes 1). */
	zomp_ws_attach(self, ZOMP_WSK_LOOP, ZOMP_SCHED_DYNAMIC, 10, 4);
	CHECK_U64(team->ws_one.chunk, 4);
	zomp_ws_detach(self);
	zomp_ws_attach(self, ZOMP_WSK_LOOP, ZOMP_SCHED_DYNAMIC, 0, 5);
	CHECK_U64(team->ws_one.chunk, 5);
	CHECK_U64(team->ws_one.count, 0);
	zomp_ws_detach(self);

	/* A single makes the descriptor too and is elected. */
	made = zomp_ws_attach(self, ZOMP_WSK_SINGLE, 0, 0, 0);
	CHECK_I64(made, 1);
	CHECK_U64(team->ws_one.kind, ZOMP_WSK_SINGLE);
	zomp_ws_detach(self);

	/* Detaching with no descriptor does nothing. */
	zomp_ws_detach(self);
	CHECK(self->cur.ws_cur == NULL);

	/* A team of one never touches the free list. */
	CHECK(team->ws_free == NULL);
	CHECK(team->ws_live == NULL);
}

/*
 * Gathers the intervals the calling thread is handed from the loop it has
 * started, checking that its chunks go up and stay below count.  A fault
 * or a full list ends the gathering at once, so that a counter that wraps
 * cannot hand out chunks until the watchdog fires.
 */
static void
gather_chunks(
	struct gather *mine,
	uint64_t count)
{
	uint64_t begin;
	uint64_t end;
	uint64_t previous_end;

	/* Gathers every interval, checking the thread's chunks go up. */
	mine->used = 0;
	mine->overflow = 0;
	previous_end = 0;
	while (__zomp_ws_next(&begin, &end) != 0) {
		if (begin >= end || end > count || begin < previous_end) {
			body_fault();
			break;
		}
		previous_end = end;
		if (mine->used >= GATHER_MAX) {
			mine->overflow = 1;
			break;
		}
		mine->list[mine->used].begin = begin;
		mine->list[mine->used].end = end;
		mine->used++;
	}
}

/*
 * The body of the huge-count cases: runs the loop and gathers the
 * intervals the thread was handed.
 */
static void
body_gather(
	void *ctx,
	int32_t thread_num)
{
	UNUSED_PARAMETER(ctx);

	/* Starts the loop, gathers its chunks and ends it with its barrier. */
	__zomp_ws_loop(cfg_count, cfg_schedule, cfg_chunk);
	gather_chunks(&gathers[thread_num], cfg_count);
	__zomp_ws_end(0);
}

/*
 * Runs one huge-count loop on a team and checks that the intervals the
 * threads were handed cover [0, count) exactly.
 */
static void
run_gather_case(
	uint32_t schedule,
	uint64_t count,
	uint64_t chunk,
	int teams)
{
	static struct interval all[SLOTS * GATHER_MAX];
	uint32_t used;
	uint32_t slot;
	uint32_t index;
	int ok;

	/* Runs the loop. */
	atomic_store_explicit(&body_bad, 0, memory_order_relaxed);
	cfg_count = count;
	cfg_schedule = schedule;
	cfg_chunk = chunk;
	__zomp_fork(body_gather, NULL, teams, 0);

	/* Puts every thread's intervals together. */
	used = 0;
	ok = 1;
	for (slot = 0; slot < (uint32_t)teams; slot++) {
		if (gathers[slot].overflow != 0)
			ok = 0;
		for (index = 0; index < gathers[slot].used; index++) {
			all[used] = gathers[slot].list[index];
			used++;
		}
	}

	/* Checks the cover and the bodies' own checks. */
	if (ok != 0 && intervals_cover(all, used, count) == 0)
		ok = 0;
	if (ok == 0 || atomic_load_explicit(&body_bad, memory_order_relaxed) != 0)
		show_case("gather", schedule, count, chunk, teams);
	CHECK(ok != 0);
	CHECK_U64(atomic_load_explicit(&body_bad, memory_order_relaxed), 0);
}

/*
 * Case 5: huge counts, with the intervals gathered and sorted.
 */
static void
test_huge(void)
{
	static const uint64_t counts[] = { 0xffffffffffffffffu, 0x100000003u };
	static const uint64_t big_chunks[] = { 0x80000000u, 0x8000000000000000u, 0xffffffffffffffffu };
	unsigned int count_index;
	unsigned int chunk_index;
	uint64_t count;
	int teams;

	/* Runs the two counts with 2 to 4 threads. */
	for (count_index = 0; count_index < sizeof(counts) / sizeof(counts[0]); count_index++) {
		count = counts[count_index];
		for (teams = 2; teams <= TEAMS; teams++) {
			/* Static without a chunk: one block per thread. */
			run_gather_case(ZOMP_SCHED_STATIC, count, 0, teams);

			/* Guided without a chunk (chunk 1): about 100 chunks to the end. */
			run_gather_case(ZOMP_SCHED_GUIDED, count, 0, teams);

			/* Static, dynamic and guided with large chunks. */
			for (chunk_index = 0; chunk_index < sizeof(big_chunks) / sizeof(big_chunks[0]); chunk_index++) {
				/* Guided takes ever larger shares of what is left; static and dynamic only if the chunks are few. */
				run_gather_case(ZOMP_SCHED_GUIDED, count, big_chunks[chunk_index], teams);
				if (count / big_chunks[chunk_index] >= 500)
					continue;
				run_gather_case(ZOMP_SCHED_STATIC, count, big_chunks[chunk_index], teams);
				run_gather_case(ZOMP_SCHED_DYNAMIC, count, big_chunks[chunk_index], teams);
			}
		}
	}
}

/*
 * The body of the nowait chain: 20 constructs in a row, then one barrier.
 */
static void
body_chain(
	void *ctx,
	int32_t thread_num)
{
	uint64_t begin;
	uint64_t end;
	uint64_t index;
	uint32_t construct;

	UNUSED_PARAMETER(ctx);
	UNUSED_PARAMETER(thread_num);

	/* Runs the constructs: dynamic, guided and single in turn, none waiting. */
	for (construct = 0; construct < CHAIN; construct++) {
		if (construct % 3 == 2) {
			if (__zomp_ws_single() != 0)
				atomic_fetch_add_explicit(&chain_singles[construct], 1, memory_order_relaxed);
		} else {
			if (construct % 3 == 0)
				__zomp_ws_loop(37, ZOMP_SCHED_DYNAMIC, 2);
			else
				__zomp_ws_loop(CHAIN_COUNT, ZOMP_SCHED_GUIDED, 1);
			while (__zomp_ws_next(&begin, &end) != 0) {
				for (index = begin; index < end; index++)
					atomic_fetch_add_explicit(&chain_marks[construct][index], 1, memory_order_relaxed);
			}
		}
		__zomp_ws_end(ZOMP_WS_NOWAIT);
	}

	/* One barrier at the end of the chain: after it every thread has left every construct. */
	__zomp_barrier();
}

/*
 * Checks the chain's tallies after a run.
 */
static void
check_chain(
	int teams)
{
	uint32_t construct;
	uint64_t index;
	uint64_t limit;
	uint32_t wrong;

	/* Every loop's iteration ran once, every single ran once. */
	wrong = 0;
	for (construct = 0; construct < CHAIN; construct++) {
		if (construct % 3 == 2) {
			if (atomic_load_explicit(&chain_singles[construct], memory_order_relaxed) != 1)
				wrong++;
			continue;
		}
		if (construct % 3 == 0)
			limit = 37;
		else
			limit = CHAIN_COUNT;
		for (index = 0; index < CHAIN_COUNT; index++) {
			if (atomic_load_explicit(&chain_marks[construct][index], memory_order_relaxed) != (index < limit ? 1u : 0u))
				wrong++;
		}
	}
	if (wrong != 0)
		printf("  chain with %d threads: %u wrong\n", teams, (unsigned int)wrong);
	CHECK_U64(wrong, 0);
}

/*
 * Case 6: the nowait chains and the descriptors' return to the free list.
 */
static void
test_chain(void)
{
	struct zomp_team *team;
	uint32_t construct;
	uint64_t index;
	uint32_t repeat;
	int teams;

	/* Runs the chain many times on each team size. */
	for (teams = 1; teams <= TEAMS; teams++) {
		for (repeat = 0; repeat < CHAIN_REPEATS; repeat++) {
			/* Clears the tallies. */
			for (construct = 0; construct < CHAIN; construct++) {
				atomic_store_explicit(&chain_singles[construct], 0, memory_order_relaxed);
				for (index = 0; index < CHAIN_COUNT; index++)
					atomic_store_explicit(&chain_marks[construct][index], 0, memory_order_relaxed);
			}

			/* Runs the chain and checks what it did. */
			__zomp_fork(body_chain, NULL, teams, 0);
			check_chain(teams);
		}

		/* After the chain every descriptor is detached: none is live, and at most 20 were ever made. */
		if (teams > 1) {
			team = top_team();
			CHECK(team != NULL);
			CHECK(team->ws_live == NULL);
			CHECK(list_length(team->ws_free) >= 1);
			CHECK(list_length(team->ws_free) <= CHAIN);
		}
	}
}

/*
 * The body of the reuse case: single constructs each followed by a
 * barrier, so that no two are alive together.
 */
static void
body_reuse(
	void *ctx,
	int32_t thread_num)
{
	uint32_t construct;

	UNUSED_PARAMETER(ctx);
	UNUSED_PARAMETER(thread_num);

	/* Runs 50 single constructs, each ended with its barrier. */
	for (construct = 0; construct < 50; construct++) {
		if (__zomp_ws_single() != 0)
			atomic_fetch_add_explicit(&chain_singles[0], 1, memory_order_relaxed);
		__zomp_ws_end(0);
	}
}

/*
 * Case 6, reuse: 50 descriptors one after another are one descriptor.
 */
static void
test_reuse(void)
{
	struct zomp_team *team;
	uint32_t before;
	int teams;

	/* Runs a region once to have the team object, then notes the free list's length. */
	for (teams = 2; teams <= TEAMS; teams++) {
		atomic_store_explicit(&chain_singles[0], 0, memory_order_relaxed);
		__zomp_fork(body_reuse, NULL, teams, 0);
		team = top_team();
		before = list_length(team->ws_free);
		CHECK(before >= 1);

		/* Runs 50 more: the free list does not grow, since each construct reuses a descriptor. */
		atomic_store_explicit(&chain_singles[0], 0, memory_order_relaxed);
		__zomp_fork(body_reuse, NULL, teams, 0);
		CHECK_U64(atomic_load_explicit(&chain_singles[0], memory_order_relaxed), 50);
		CHECK_U64(list_length(team->ws_free), before);
		CHECK(team->ws_live == NULL);
	}
}

/*
 * The body of the run-ahead case: thread 0 passes several constructs before
 * the others begin.
 */
static void
body_ahead(
	void *ctx,
	int32_t thread_num)
{
	uint64_t begin;
	uint64_t end;
	uint64_t index;
	uint32_t construct;

	UNUSED_PARAMETER(ctx);

	/* The other threads wait until thread 0 has run all the constructs. */
	if (thread_num != 0) {
		while (atomic_load_explicit(&ahead_go, memory_order_acquire) == 0)
			sched_yield();
	}

	/* Runs the constructs without waiting: loops (count 10, chunk 1) and singles in turn. */
	for (construct = 0; construct < AHEAD; construct++) {
		if (construct % 2 == 1) {
			if (__zomp_ws_single() != 0) {
				atomic_fetch_add_explicit(&ahead_singles[construct], 1, memory_order_relaxed);
				if (thread_num == 0)
					atomic_fetch_add_explicit(&ahead_by_zero, 1, memory_order_relaxed);
			}
		} else {
			__zomp_ws_loop(10, ZOMP_SCHED_DYNAMIC, 1);
			while (__zomp_ws_next(&begin, &end) != 0) {
				for (index = begin; index < end; index++)
					atomic_fetch_add_explicit(&ahead_marks[construct][index], 1, memory_order_relaxed);
				if (thread_num == 0)
					atomic_fetch_add_explicit(&ahead_by_zero, 1, memory_order_relaxed);
			}
		}
		__zomp_ws_end(ZOMP_WS_NOWAIT);
	}

	/* Thread 0 looks at how many descriptors are alive, then lets the others in. */
	if (thread_num == 0) {
		ahead_live = list_length(zomp_self_get()->cur.team->ws_live);
		atomic_store_explicit(&ahead_go, 1, memory_order_release);
	}

	/* The team meets again. */
	__zomp_barrier();
}

/*
 * Case 6, run-ahead: a thread passes five nowait constructs before the
 * others start; five descriptors are alive at once, and the others find
 * them (the constructs they find already done hand them nothing).
 */
static void
test_ahead(void)
{
	struct zomp_team *team;
	uint32_t construct;
	uint32_t index;
	uint32_t wrong;
	int teams;

	/* Runs it on each team of 2 to 4. */
	for (teams = 2; teams <= TEAMS; teams++) {
		/* Clears the tallies and the start flag. */
		atomic_store_explicit(&ahead_go, 0, memory_order_relaxed);
		atomic_store_explicit(&ahead_by_zero, 0, memory_order_relaxed);
		for (construct = 0; construct < AHEAD; construct++) {
			atomic_store_explicit(&ahead_singles[construct], 0, memory_order_relaxed);
			for (index = 0; index < 10; index++)
				atomic_store_explicit(&ahead_marks[construct][index], 0, memory_order_relaxed);
		}

		/* Runs the region. */
		__zomp_fork(body_ahead, NULL, teams, 0);

		/* Five were alive together, and every construct did its work once, all of it on thread 0 (the others came too late). */
		CHECK_U64(ahead_live, AHEAD);
		wrong = 0;
		for (construct = 0; construct < AHEAD; construct++) {
			if (construct % 2 == 1) {
				if (atomic_load_explicit(&ahead_singles[construct], memory_order_relaxed) != 1)
					wrong++;
			} else {
				for (index = 0; index < 10; index++) {
					if (atomic_load_explicit(&ahead_marks[construct][index], memory_order_relaxed) != 1)
						wrong++;
				}
			}
		}
		CHECK_U64(wrong, 0);
		CHECK_U64(atomic_load_explicit(&ahead_by_zero, memory_order_relaxed), 3 * 10 + 2);

		/* All descriptors came back. */
		team = top_team();
		CHECK(team->ws_live == NULL);
		CHECK(list_length(team->ws_free) >= AHEAD);
	}
}

/*
 * The arrivals of the end-barrier case: how many rounds each thread has
 * written before its end.
 */
static _Atomic uint32_t end_arrivals[SLOTS];

/*
 * The body of the end-barrier case: each thread writes its round, ends a
 * loop that has no nowait, and then every thread's round must be there.
 */
static void
body_end_barrier(
	void *ctx,
	int32_t thread_num)
{
	uint64_t begin;
	uint64_t end;
	uint32_t round;
	int32_t other;
	int32_t size;

	UNUSED_PARAMETER(ctx);

	/* Runs 2000 rounds of a loop with its end. */
	size = __zomp_team_size();
	for (round = 1; round <= 2000; round++) {
		__zomp_ws_loop(1, ZOMP_SCHED_DYNAMIC, 1);
		while (__zomp_ws_next(&begin, &end) != 0)
			;
		atomic_store_explicit(&end_arrivals[thread_num], round, memory_order_relaxed);
		__zomp_ws_end(0);

		/* Past the end every thread has written this round: the end waited for all. */
		for (other = 0; other < size; other++) {
			if (atomic_load_explicit(&end_arrivals[other], memory_order_relaxed) < round)
				body_fault();
		}

		/* A second wait keeps a fast thread from writing the next round before the others have looked. */
		__zomp_barrier();
	}
}

/*
 * Case 6, end: a worksharing end without nowait waits for the whole team.
 */
static void
test_end_barrier(void)
{
	int teams;
	uint32_t slot;

	/* Runs it on teams of 2 to 4. */
	for (teams = 2; teams <= TEAMS; teams++) {
		for (slot = 0; slot < SLOTS; slot++)
			atomic_store_explicit(&end_arrivals[slot], 0, memory_order_relaxed);
		atomic_store_explicit(&body_bad, 0, memory_order_relaxed);
		__zomp_fork(body_end_barrier, NULL, teams, 0);
		CHECK_U64(atomic_load_explicit(&body_bad, memory_order_relaxed), 0);
	}
}

/*
 * The body of the single case.
 */
static void
body_singles(
	void *ctx,
	int32_t thread_num)
{
	uint32_t index;
	uint32_t flags;

	UNUSED_PARAMETER(thread_num);

	/* The first region waits at each end, the second does not (ctx tells). */
	flags = 0;
	if (ctx != NULL)
		flags = ZOMP_WS_NOWAIT;

	/* Runs the singles; each counts the thread that was elected. */
	for (index = 0; index < SINGLES; index++) {
		if (__zomp_ws_single() != 0)
			atomic_fetch_add_explicit(&single_counts[index], 1, memory_order_relaxed);
		__zomp_ws_end(flags);
	}

	/* One barrier makes every thread's end happen before the check. */
	__zomp_barrier();
}

/*
 * Case 7: 10^4 single constructs, each run by exactly one thread.
 */
static void
test_singles(void)
{
	uint32_t index;
	uint32_t wrong;
	int teams;
	int nowait;

	/* Runs it with and without nowait on each team size. */
	for (nowait = 0; nowait <= 1; nowait++) {
		for (teams = 1; teams <= TEAMS; teams++) {
			for (index = 0; index < SINGLES; index++)
				atomic_store_explicit(&single_counts[index], 0, memory_order_relaxed);
			__zomp_fork(body_singles, nowait != 0 ? (void *)&nowait : NULL, teams, 0);

			wrong = 0;
			for (index = 0; index < SINGLES; index++) {
				if (atomic_load_explicit(&single_counts[index], memory_order_relaxed) != 1)
					wrong++;
			}
			CHECK_U64(wrong, 0);
		}
	}
}

/*
 * The body of the mixed chain: static loops among the constructs that make
 * descriptors.
 */
static void
body_mixed(
	void *ctx,
	int32_t thread_num)
{
	uint64_t begin;
	uint64_t end;
	struct zomp_thread *self;
	uint32_t construct;
	uint32_t kind;
	int expect_descriptor;

	UNUSED_PARAMETER(ctx);
	UNUSED_PARAMETER(thread_num);

	/* Runs 15 constructs: static, dynamic, static with a chunk, guided, ordered static, repeated. */
	self = zomp_self_get();
	for (construct = 0; construct < MIXED; construct++) {
		kind = construct % 5;
		if (kind == 0) {
			__zomp_ws_loop(9, ZOMP_SCHED_STATIC, 0);
			expect_descriptor = 0;
		} else if (kind == 1) {
			__zomp_ws_loop(9, ZOMP_SCHED_DYNAMIC, 2);
			expect_descriptor = 1;
		} else if (kind == 2) {
			__zomp_ws_loop(9, ZOMP_SCHED_STATIC, 2);
			expect_descriptor = 0;
		} else if (kind == 3) {
			__zomp_ws_loop(9, ZOMP_SCHED_GUIDED, 1);
			expect_descriptor = 1;
		} else {
			__zomp_ws_loop(9, ZOMP_SCHED_STATIC | ZOMP_SCHED_ORDERED, 0);
			expect_descriptor = 1;
		}

		/* Only the dynamic, guided and ordered loops make a descriptor (a static loop with ordered shares one). */
		if (expect_descriptor != 0 && self->cur.ws_cur == NULL)
			body_fault();
		if (expect_descriptor == 0 && self->cur.ws_cur != NULL)
			body_fault();

		/* Takes every chunk and marks it. */
		while (__zomp_ws_next(&begin, &end) != 0) {
			if (begin >= end || end > 9)
				body_fault();
			while (begin < end) {
				atomic_fetch_add_explicit(&chain_marks[construct][begin], 1, memory_order_relaxed);
				begin++;
			}
		}
		__zomp_ws_end(ZOMP_WS_NOWAIT);
		if (self->cur.ws_cur != NULL)
			body_fault();
	}

	/* Every thread has counted every construct, the static ones too. */
	if (self->cur.ws_seq != MIXED)
		body_fault();
	__zomp_barrier();
}

/*
 * Case 8: the sequence numbers stay in step through static loops.
 */
static void
test_mixed(void)
{
	uint32_t construct;
	uint32_t index;
	uint32_t wrong;
	int teams;

	/* Runs the chain on each team size; each loop covers 9 iterations once. */
	for (teams = 1; teams <= TEAMS; teams++) {
		for (construct = 0; construct < CHAIN; construct++) {
			for (index = 0; index < CHAIN_COUNT; index++)
				atomic_store_explicit(&chain_marks[construct][index], 0, memory_order_relaxed);
		}
		atomic_store_explicit(&body_bad, 0, memory_order_relaxed);
		__zomp_fork(body_mixed, NULL, teams, 0);

		wrong = 0;
		for (construct = 0; construct < MIXED; construct++) {
			for (index = 0; index < 9; index++) {
				if (atomic_load_explicit(&chain_marks[construct][index], memory_order_relaxed) != 1)
					wrong++;
			}
		}
		CHECK_U64(wrong, 0);
		CHECK_U64(atomic_load_explicit(&body_bad, memory_order_relaxed), 0);
	}
}

/*
 * The body of the nested serialized region: loop, single and barrier on a
 * team of one.
 */
static void
body_inner(
	void *ctx,
	int32_t thread_num)
{
	uint64_t begin;
	uint64_t end;

	UNUSED_PARAMETER(ctx);

	/* The inner team has one thread, numbered 0 whatever the outer number. */
	if (thread_num != 0 || __zomp_thread_num() != 0 || __zomp_team_size() != 1)
		body_fault();

	/* A dynamic loop of 5 iterations: the one thread takes all. */
	__zomp_ws_loop(NEST_INNER_COUNT, ZOMP_SCHED_DYNAMIC, 2);
	while (__zomp_ws_next(&begin, &end) != 0)
		atomic_fetch_add_explicit(&nest_inner_iterations, (uint32_t)(end - begin), memory_order_relaxed);
	__zomp_ws_end(0);

	/* A single: the one thread is elected. */
	if (__zomp_ws_single() != 0)
		atomic_fetch_add_explicit(&nest_inner_singles, 1, memory_order_relaxed);
	__zomp_ws_end(0);

	/* A barrier and a static loop end the inner region. */
	__zomp_barrier();
	__zomp_ws_loop(NEST_INNER_COUNT, ZOMP_SCHED_STATIC, 0);
	while (__zomp_ws_next(&begin, &end) != 0)
		atomic_fetch_add_explicit(&nest_inner_iterations, (uint32_t)(end - begin), memory_order_relaxed);
	__zomp_ws_end(0);
}

/*
 * The body of the nested case's outer region.
 */
static void
body_outer(
	void *ctx,
	int32_t thread_num)
{
	uint64_t begin;
	uint64_t end;
	uint32_t repeat;

	UNUSED_PARAMETER(ctx);

	/* Repeats: a nested serialized region, then an outer loop and an outer single. */
	for (repeat = 0; repeat < NEST_REPS; repeat++) {
		/* The inner region is a team of one by num_threads(1) and by a false if clause, in turn. */
		if (repeat % 2 == 0)
			__zomp_fork(body_inner, NULL, 1, 0);
		else
			__zomp_fork(body_inner, NULL, 4, ZOMP_FORK_SERIAL);

		/* The outer thread has its own number back. */
		if (__zomp_thread_num() != thread_num)
			body_fault();

		/* The outer loop still hands each iteration to one thread. */
		__zomp_ws_loop(NEST_OUTER_COUNT, ZOMP_SCHED_DYNAMIC, 1);
		while (__zomp_ws_next(&begin, &end) != 0) {
			while (begin < end) {
				atomic_fetch_add_explicit(&nest_outer_marks[repeat][begin], 1, memory_order_relaxed);
				begin++;
			}
		}
		__zomp_ws_end(0);

		/* The outer single is still elected once. */
		if (__zomp_ws_single() != 0)
			atomic_fetch_add_explicit(&nest_outer_singles[repeat], 1, memory_order_relaxed);
		__zomp_ws_end(0);
	}
}

/*
 * Case 9: worksharing in a nested serialized region, and after it.
 */
static void
test_nested(void)
{
	uint32_t repeat;
	uint32_t index;
	uint32_t wrong;
	int teams;

	/* Runs it on teams of 2 to 4 (a team of one has no worker to be inside of). */
	for (teams = 2; teams <= TEAMS; teams++) {
		for (repeat = 0; repeat < NEST_REPS; repeat++) {
			atomic_store_explicit(&nest_outer_singles[repeat], 0, memory_order_relaxed);
			for (index = 0; index < NEST_OUTER_COUNT; index++)
				atomic_store_explicit(&nest_outer_marks[repeat][index], 0, memory_order_relaxed);
		}
		atomic_store_explicit(&nest_inner_iterations, 0, memory_order_relaxed);
		atomic_store_explicit(&nest_inner_singles, 0, memory_order_relaxed);
		atomic_store_explicit(&body_bad, 0, memory_order_relaxed);
		__zomp_fork(body_outer, NULL, teams, 0);

		/* Every outer iteration and single ran once. */
		wrong = 0;
		for (repeat = 0; repeat < NEST_REPS; repeat++) {
			if (atomic_load_explicit(&nest_outer_singles[repeat], memory_order_relaxed) != 1)
				wrong++;
			for (index = 0; index < NEST_OUTER_COUNT; index++) {
				if (atomic_load_explicit(&nest_outer_marks[repeat][index], memory_order_relaxed) != 1)
					wrong++;
			}
		}
		CHECK_U64(wrong, 0);

		/* Every thread ran its two inner loops of 5 iterations and its inner single, NEST_REPS times. */
		CHECK_U64(atomic_load_explicit(&nest_inner_iterations, memory_order_relaxed), (uint64_t)teams * NEST_REPS * 2 * NEST_INNER_COUNT);
		CHECK_U64(atomic_load_explicit(&nest_inner_singles, memory_order_relaxed), (uint64_t)teams * NEST_REPS);
		CHECK_U64(atomic_load_explicit(&body_bad, memory_order_relaxed), 0);
	}
}

/*
 * Case 10: the width of the descriptor's counters.
 */

/*
 * Whether the counters are expected to be 32 bits wide, decided here and not
 * from the header's macro, so that a header that ignores
 * ZOMP_TEST_WS_NARROW is caught.
 */
#if defined(ZOMP_TEST_WS_NARROW) || UINTPTR_MAX <= 0xffffffffu
#define EXPECT_NARROW 1
#else
#define EXPECT_NARROW 0
#endif

/*
 * The largest count a 32-bit counter holds.
 */
#define NARROW_MAX 0xffffffffu

/*
 * The loops of one fork of the reuse chain, and what they gathered, by
 * thread number.
 */
#define C10_LOOPS 4
static struct gather c10_gathers[TEAMS][C10_LOOPS];

/*
 * The threads that have started the loop of the contention case.
 */
static _Atomic uint32_t c10_arrived;

/*
 * Whether the loop of c10_body waits for the whole team before it takes its
 * first chunk.
 */
static int c10_wait;

/*
 * One row of the dynamic table: a count and a chunk, the number of chunks
 * and the size of the last one (n = ceil(count / chunk), last = count -
 * (n - 1) * chunk, computed by hand).  A chunk of 0 is 1.
 */
struct dynamic_row {
	uint64_t count;
	uint64_t chunk;
	uint64_t chunks;
	uint64_t last;
};

/*
 * One row of the guided table: a count and the size of the first chunk for
 * 1 to 4 threads, ceil(count / p) by hand.
 */
struct guided_row {
	uint64_t count;
	uint64_t first[4];
};

/*
 * Reports whether the descriptor of a loop of count iterations is expected
 * to count in the wide fields.
 */
static int
expect_wide(
	uint64_t count)
{
	/* Only 32-bit counters have a count that does not fit. */
	if (EXPECT_NARROW != 0 && count > NARROW_MAX)
		return 1;
	return 0;
}

/*
 * Checks, from a thread of the team just after it attached, that the
 * descriptor is in the state a reused one must be in.  Another thread may
 * already have moved the counter in use, to at most count; the fields
 * nobody moves are exactly 0.  The wide fields are read under the team's
 * lock, which is how they are written.
 */
static void
check_fresh(
	uint64_t count)
{
	struct zomp_thread *self;
	struct zomp_team *team;
	struct zomp_ws *ws;
	uint64_t next_wide;
	uint64_t ordered_wide;
	uint64_t next;

	/* Finds the descriptor of the loop just started. */
	self = zomp_self_get();
	team = self->cur.team;
	ws = self->cur.ws_cur;
	if (ws == NULL) {
		body_fault();
		return;
	}

	/* Reads the plain fields under the lock the maker and the counting thread use. */
	if (team->size > 1)
		pthread_mutex_lock(&team->ws_mutex);
	next_wide = ws->next_wide;
	ordered_wide = ws->ordered_wide;
	if (team->size > 1)
		pthread_mutex_unlock(&team->ws_mutex);
	next = atomic_load_explicit(&ws->next, memory_order_relaxed);

	/* The ordered counters are never moved before the ordered constructs run. */
	if (ordered_wide != 0 || atomic_load_explicit(&ws->ordered_next, memory_order_relaxed) != 0)
		body_fault();

	/* The wide descriptor counts in next_wide and leaves next alone, the other the reverse. */
	if (ws->wide != 0) {
		if (next != 0 || next_wide > count)
			body_fault();
	} else {
		if (next_wide != 0 || next > count)
			body_fault();
	}
}

/*
 * Runs one loop on the calling thread of a team, with the checks of case
 * 10: the descriptor's wide flag, its fresh state, and then the gathering
 * of the thread's chunks.  The loop ends with flags.
 */
static void
c10_loop(
	struct gather *mine,
	uint64_t count,
	uint32_t schedule,
	uint64_t chunk,
	uint32_t flags,
	int wait_all)
{
	struct zomp_ws *ws;

	/* Starts the loop. */
	__zomp_ws_loop(count, schedule, chunk);
	ws = zomp_self_get()->cur.ws_cur;

	/* The wide flag follows the count, and a reused descriptor is in its initial state. */
	if (ws != NULL && (ws->wide != 0) != expect_wide(count))
		body_fault();
	check_fresh(count);

	/* Lets the whole team start before any chunk is taken, so that the counter is contended. */
	if (wait_all != 0) {
		atomic_fetch_add_explicit(&c10_arrived, 1, memory_order_relaxed);
		while (atomic_load_explicit(&c10_arrived, memory_order_relaxed) < cfg_teams)
			sched_yield();
	}

	/* Gathers the chunks and ends the loop. */
	gather_chunks(mine, count);
	__zomp_ws_end(flags);
}

/*
 * The body of the loops of the dynamic and guided tables, the contention
 * case and the static case.
 */
static void
c10_body(
	void *ctx,
	int32_t thread_num)
{
	UNUSED_PARAMETER(ctx);

	/* Runs the configured loop. */
	c10_loop(&gathers[thread_num], cfg_count, cfg_schedule, cfg_chunk, 0, c10_wait);
}

/*
 * Runs the configured loop on a team and puts the intervals of all threads
 * in one sorted list that must cover [0, count).  Reports the number of
 * intervals, or 0xffffffff when the cover or a body's own check failed.
 */
static uint32_t
c10_run(
	uint32_t schedule,
	uint64_t count,
	uint64_t chunk,
	int teams,
	int wait_all,
	struct interval *all)
{
	uint32_t used;
	uint32_t slot;
	uint32_t index;
	int ok;

	/* Runs the loop. */
	atomic_store_explicit(&body_bad, 0, memory_order_relaxed);
	atomic_store_explicit(&c10_arrived, 0, memory_order_relaxed);
	cfg_count = count;
	cfg_schedule = schedule;
	cfg_chunk = chunk;
	cfg_teams = (uint32_t)teams;
	c10_wait = wait_all;
	__zomp_fork(c10_body, NULL, teams, 0);

	/* Puts every thread's intervals together. */
	used = 0;
	ok = 1;
	for (slot = 0; slot < (uint32_t)teams; slot++) {
		if (gathers[slot].overflow != 0)
			ok = 0;
		for (index = 0; index < gathers[slot].used; index++) {
			all[used] = gathers[slot].list[index];
			used++;
		}
	}

	/* Checks the cover and the bodies' own checks. */
	if (ok != 0 && intervals_cover(all, used, count) == 0)
		ok = 0;
	if (ok == 0 || atomic_load_explicit(&body_bad, memory_order_relaxed) != 0) {
		show_case("c10", schedule, count, chunk, teams);
		CHECK(0);
		return 0xffffffffu;
	}
	return used;
}

/*
 * Case 10.1: the size of the counters.
 */
static void
test_width_field(void)
{
	/* Records the width the run is using. */
	if (EXPECT_NARROW != 0)
		printf("ws: counters 32 bits\n");
	else
		printf("ws: counters 64 bits\n");

	/* The header's choice matches the one made here, and so do the fields. */
	CHECK_U64(ZOMP_WS_NARROW, EXPECT_NARROW);
	if (EXPECT_NARROW != 0) {
		CHECK_U64(sizeof(((struct zomp_ws *)0)->next), 4);
		CHECK_U64(sizeof(((struct zomp_ws *)0)->ordered_next), 4);
		CHECK_U64(ZOMP_WS_WORD_MAX, 0xffffffffu);
	} else {
		CHECK_U64(sizeof(((struct zomp_ws *)0)->next), 8);
		CHECK_U64(sizeof(((struct zomp_ws *)0)->ordered_next), 8);
		CHECK_U64(ZOMP_WS_WORD_MAX, 0xffffffffffffffffu);
	}
}

/*
 * Case 10.2: dynamic loops at the edge of 2^32 - 1 iterations.
 */
static void
test_width_dynamic(void)
{
	static const struct dynamic_row rows[] = {
		{ 0, 0, 0, 0 },
		{ 1, 0, 1, 1 },
		{ 4294967295u, 268435456u, 16, 268435455u },
		{ 4294967296u, 268435456u, 16, 268435456u },
		{ 4294967299u, 268435456u, 17, 3 },
		{ 18446744073709551615u, 1152921504606846976u, 16, 1152921504606846975u }
	};
	static struct interval all[SLOTS * GATHER_MAX];
	unsigned int row;
	int teams;
	uint32_t used;
	uint32_t index;
	uint64_t chunk;
	uint64_t size;
	int ok;

	/* Runs each row with 1 to 4 threads. */
	for (row = 0; row < sizeof(rows) / sizeof(rows[0]); row++) {
		for (teams = 1; teams <= TEAMS; teams++) {
			used = c10_run(ZOMP_SCHED_DYNAMIC, rows[row].count, rows[row].chunk, teams, 0, all);
			if (used == 0xffffffffu)
				continue;

			/* The number of chunks is the hand-computed one. */
			CHECK_U64(used, rows[row].chunks);

			/* Every chunk but the one that ends at count has the chunk's size; that one has the hand-computed size. */
			chunk = rows[row].chunk;
			if (chunk == 0)
				chunk = 1;
			ok = 1;
			for (index = 0; index < used; index++) {
				size = all[index].end - all[index].begin;
				if (all[index].end == rows[row].count) {
					if (size != rows[row].last)
						ok = 0;
				} else if (size != chunk) {
					ok = 0;
				}
			}
			if (ok == 0)
				show_case("c10 dynamic shape", ZOMP_SCHED_DYNAMIC, rows[row].count, rows[row].chunk, teams);
			CHECK(ok != 0);
		}
	}
}

/*
 * Case 10.3: guided loops at the edge of 2^32 - 1 iterations; the first
 * chunk is ceil(count / p) (the first claim sees all of count left).
 */
static void
test_width_guided(void)
{
	static const struct guided_row rows[] = {
		{ 4294967295u, { 4294967295u, 2147483648u, 1431655765u, 1073741824u } },
		{ 4294967296u, { 4294967296u, 2147483648u, 1431655766u, 1073741824u } },
		{ 4294967299u, { 4294967299u, 2147483650u, 1431655767u, 1073741825u } },
		{ 18446744073709551615u, { 18446744073709551615u, 9223372036854775808u, 6148914691236517205u, 4611686018427387904u } }
	};
	static struct interval all[SLOTS * GATHER_MAX];
	unsigned int row;
	int teams;
	uint32_t used;
	uint32_t index;
	int found;

	/* Runs each row with 1 to 4 threads. */
	for (row = 0; row < sizeof(rows) / sizeof(rows[0]); row++) {
		for (teams = 1; teams <= TEAMS; teams++) {
			used = c10_run(ZOMP_SCHED_GUIDED, rows[row].count, 0, teams, 0, all);
			if (used == 0xffffffffu)
				continue;

			/* The chunk that begins at 0 has the hand-computed size. */
			found = 0;
			for (index = 0; index < used; index++) {
				if (all[index].begin == 0) {
					found = 1;
					CHECK_U64(all[index].end, rows[row].first[teams - 1]);
				}
			}
			CHECK(found != 0);
		}
	}
}

/*
 * Sets the fields of every descriptor on the top team's free list to values
 * a new loop must not keep.
 */
static void
poison_free_list(void)
{
	struct zomp_team *team;
	struct zomp_ws *ws;

	/* Does nothing before the first region. */
	team = top_team();
	if (team == NULL)
		return;

	/* Writes into each free descriptor values that are above every count of the case. */
	for (ws = team->ws_free; ws != NULL; ws = ws->link) {
		atomic_store_explicit(&ws->next, ZOMP_WS_WORD_MAX, memory_order_relaxed);
		atomic_store_explicit(&ws->ordered_next, 7, memory_order_relaxed);
		ws->next_wide = 0xffffffffffffffffu;
		ws->ordered_wide = 7;
	}
}

/*
 * The body of Case 10.4: four loops in a row, three of them nowait.
 */
static void
c10_chain_body(
	void *ctx,
	int32_t thread_num)
{
	UNUSED_PARAMETER(ctx);

	/* Runs two loops of 2^32 + 3 iterations in chunks of 2^30, one of 1000 in chunks of 3, and a guided one of 2^32 with a barrier. */
	c10_loop(&c10_gathers[thread_num][0], 4294967299u, ZOMP_SCHED_DYNAMIC, 1073741824u, ZOMP_WS_NOWAIT, 0);
	c10_loop(&c10_gathers[thread_num][1], 4294967299u, ZOMP_SCHED_DYNAMIC, 1073741824u, ZOMP_WS_NOWAIT, 0);
	c10_loop(&c10_gathers[thread_num][2], 1000, ZOMP_SCHED_DYNAMIC, 3, ZOMP_WS_NOWAIT, 0);
	c10_loop(&c10_gathers[thread_num][3], 4294967296u, ZOMP_SCHED_GUIDED, 1073741824u, 0, 0);
}

/*
 * Case 10.4 and 10.7: consecutive loops reuse descriptors; each must count
 * from 0 again whatever the reused descriptor held.
 */
static void
test_width_reuse(void)
{
	static const uint64_t counts[C10_LOOPS] = { 4294967299u, 4294967299u, 1000, 4294967296u };
	static const uint64_t chunks[C10_LOOPS] = { 1073741824u, 1073741824u, 3, 1073741824u };
	static const uint64_t numbers[C10_LOOPS] = { 5, 5, 334, 0 };
	static const uint64_t lasts[C10_LOOPS] = { 3, 3, 1, 0 };
	static struct interval all[TEAMS * GATHER_MAX];
	int teams;
	unsigned int repeat;
	unsigned int loop;
	uint32_t slot;
	uint32_t used;
	uint32_t index;
	uint64_t size;
	int ok;

	/* Runs the chain three times on each team, with the free descriptors poisoned before each. */
	for (teams = 2; teams <= TEAMS; teams++) {
		for (repeat = 0; repeat < 3; repeat++) {
			poison_free_list();
			atomic_store_explicit(&body_bad, 0, memory_order_relaxed);
			cfg_teams = (uint32_t)teams;
			__zomp_fork(c10_chain_body, NULL, teams, 0);
			CHECK_U64(atomic_load_explicit(&body_bad, memory_order_relaxed), 0);

			/* Each loop's chunks, put together, cover its count. */
			for (loop = 0; loop < C10_LOOPS; loop++) {
				used = 0;
				ok = 1;
				for (slot = 0; slot < (uint32_t)teams; slot++) {
					if (c10_gathers[slot][loop].overflow != 0)
						ok = 0;
					for (index = 0; index < c10_gathers[slot][loop].used; index++) {
						all[used] = c10_gathers[slot][loop].list[index];
						used++;
					}
				}
				if (ok != 0 && intervals_cover(all, used, counts[loop]) == 0)
					ok = 0;
				if (ok == 0)
					show_case("c10 reuse", ZOMP_SCHED_DYNAMIC, counts[loop], chunks[loop], teams);
				CHECK(ok != 0);

				/* The dynamic loops have the hand-computed number of chunks and a short last one. */
				if (ok != 0 && numbers[loop] != 0) {
					CHECK_U64(used, numbers[loop]);
					for (index = 0; index < used; index++) {
						size = all[index].end - all[index].begin;
						if (all[index].end == counts[loop])
							CHECK_U64(size, lasts[loop]);
						else
							CHECK_U64(size, chunks[loop]);
					}
				}
			}
		}
	}
}

/*
 * Case 10.5: a static schedule that makes a descriptor (ordered) keeps its
 * blocks, even when the descriptor counts in the wide fields.
 */
static void
test_width_static(void)
{
	static const uint64_t begins[3][4] = {
		{ 0, 2147483650u, 0, 0 },
		{ 0, 1431655767u, 2863311533u, 0 },
		{ 0, 1073741825u, 2147483650u, 3221225475u }
	};
	static const uint64_t ends[3][4] = {
		{ 2147483650u, 4294967299u, 0, 0 },
		{ 1431655767u, 2863311533u, 4294967299u, 0 },
		{ 1073741825u, 2147483650u, 3221225475u, 4294967299u }
	};
	static struct interval all[SLOTS * GATHER_MAX];
	int teams;
	int thread;
	uint32_t used;

	/* Runs the loop with 2 to 4 threads. */
	for (teams = 2; teams <= TEAMS; teams++) {
		used = c10_run(ZOMP_SCHED_STATIC | ZOMP_SCHED_ORDERED, 4294967299u, 0, teams, 0, all);
		if (used == 0xffffffffu)
			continue;

		/* Each thread has the one block of the hand-computed split. */
		CHECK_U64(used, (uint64_t)teams);
		for (thread = 0; thread < teams; thread++) {
			CHECK_U64(gathers[thread].used, 1);
			CHECK_U64(gathers[thread].list[0].begin, begins[teams - 2][thread]);
			CHECK_U64(gathers[thread].list[0].end, ends[teams - 2][thread]);
		}
	}
}

/*
 * Case 10.6: all the threads take chunks of one wide descriptor at the same
 * time (2^32 iterations in 1024 chunks of 2^22); under ThreadSanitizer a
 * counter moved without the lock is reported.
 */
static void
test_width_contention(void)
{
	static struct interval all[SLOTS * GATHER_MAX];
	int teams;
	uint32_t used;
	uint32_t index;
	int ok;

	/* Runs the loop with 2 to 4 threads, each waiting for the others before its first chunk. */
	for (teams = 2; teams <= TEAMS; teams++) {
		used = c10_run(ZOMP_SCHED_DYNAMIC, 4294967296u, 4194304u, teams, 1, all);
		if (used == 0xffffffffu)
			continue;

		/* There are 1024 chunks of 2^22. */
		CHECK_U64(used, 1024);
		ok = 1;
		for (index = 0; index < used; index++) {
			if (all[index].end - all[index].begin != 4194304u)
				ok = 0;
		}
		CHECK(ok != 0);
	}
}

/*
 * Case 10.
 */
static void
test_width(void)
{
	/* Runs the sub-cases. */
	test_width_field();
	test_width_dynamic();
	test_width_guided();
	test_width_reuse();
	test_width_static();
	test_width_contention();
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

	/* Runs the cases. */
	test_resolve();
	test_pure_tables();
	test_pure_cover();
	test_attach_one();
	test_matrix();
	test_huge();
	test_chain();
	test_reuse();
	test_ahead();
	test_end_barrier();
	test_singles();
	test_mixed();
	test_nested();
	test_width();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_ws");
	return status;
}
