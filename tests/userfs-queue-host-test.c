/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit and exhaustive state-space tests for src/kern/fs/userfs-queue.c.
 *
 * Exercises every transition of the request/notice lifecycle, outstanding
 * limits (256/257, abandoned requests counted, notices uncounted), copyout
 * isolation, untake head-reinsertion, drain vs drain_requests semantics, and
 * an exhaustive depth-8 exploration of all valid operation sequences over
 * three requests and one notice.
 */

#define _XOPEN_SOURCE 700

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kern/fs/userfs-queue.h"

/* Event pool parameters for the exhaustive depth-8 state-space search. */
#define DFS_REQ_COUNT		3U
#define DFS_EVENT_COUNT		4U
#define DFS_NOTICE_INDEX	3U
#define DFS_MAX_DEPTH		8U

/* Location of one event inside the shadow model used by the exhaustive search. */
enum sim_location {
	SIM_LOC_UNUSED,
	SIM_LOC_WAITING,
	SIM_LOC_COPYING,
	SIM_LOC_TAKEN,
	SIM_LOC_RETIRED
};

/* Shadow tracking record for one event in the depth-8 exhaustive search. */
struct sim_event_meta {
	enum sim_location loc;
	unsigned is_notice;
	unsigned retired_count;
	unsigned done_abandoned;
	uint64_t id;
	uint64_t order;
	uint64_t queued;
	enum userfs_event_state state;
	unsigned copy_abandoned;
	unsigned copy_drained;
	int error;
};

/* Complete serializable snapshot of the queue and its 4 events for DFS backtracking. */
struct sim_snapshot {
	struct sim_event_meta meta[DFS_EVENT_COUNT];
	unsigned waiting_order[DFS_EVENT_COUNT];
	unsigned waiting_len;
	unsigned copying_order[DFS_EVENT_COUNT];
	unsigned copying_len;
	unsigned taken_order[DFS_EVENT_COUNT];
	unsigned taken_len;
	uint64_t next_id;
	uint64_t next_order;
	unsigned outstanding;
	uint64_t clock_ms;
};

/* Total number of individual assertions evaluated during the test run. */
static uint64_t check_count;

/* Total number of assertions that failed during the test run. */
static uint64_t failure_count;

/* Number of states visited during the exhaustive depth-8 search. */
static uint64_t dfs_states_visited;

/* Live queue and event array mutated during the exhaustive search. */
static struct userfs_queue dfs_queue;
static struct userfs_event dfs_events[DFS_EVENT_COUNT];

static void check_int(int actual, int expected, const char *label);
static void check_uint(unsigned actual, unsigned expected, const char *label);
static void check_u64(uint64_t actual, uint64_t expected, const char *label);
static void check_ptr(const void *actual, const void *expected, const char *label);
static int event_index_of(const struct userfs_event *event);
static void restore_snapshot(const struct sim_snapshot *snap);
static void capture_snapshot(const struct sim_snapshot *prev, struct sim_snapshot *out);
static void verify_dfs_invariants(const struct sim_snapshot *snap);
static void verify_dfs_teardown(const struct sim_snapshot *snap);
static void dfs_explore(const struct sim_snapshot *snap, unsigned depth);
static void test_transitions_and_copying(void);
static void test_untake_and_ordering(void);
static void test_drain_and_drain_requests(void);
static void test_many_notices_drain_and_oldest(void);
static void test_outstanding_cap_and_abandoned(void);
static void test_detached_guards_and_has_notices(void);
static void test_id_wrap_and_null_guards(void);
static void test_exhaustive_depth8(void);

/*
 * Runs every queue unit test and exhaustive state-space search and reports status.
 */
int
main(void)
{
	/* Initializes global counters. */
	check_count = 0U;
	failure_count = 0U;
	dfs_states_visited = 0U;

	/* Runs targeted deterministic tests for every transition and invariant. */
	test_transitions_and_copying();
	test_untake_and_ordering();
	test_drain_and_drain_requests();
	test_many_notices_drain_and_oldest();
	test_outstanding_cap_and_abandoned();
	test_detached_guards_and_has_notices();
	test_id_wrap_and_null_guards();

	/* Runs the exhaustive depth-8 search over 3 requests and 1 notice. */
	test_exhaustive_depth8();

	/* Prints the total number of comparisons evaluated by the suite. */
	printf("dfs_states: %llu\n", (unsigned long long)dfs_states_visited);
	printf("checks: %llu\n", (unsigned long long)check_count);

	/* Reports overall failure when any assertion failed. */
	if (failure_count != 0U) {
		printf("userfs-queue-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: every queue unit and exhaustive search check passed. */
	printf("userfs-queue-host-test: PASS\n");
	return 0;
}

/* Records one signed integer comparison. */
static void
check_int(
	int actual,
	int expected,
	const char *label)
{
	/* Counts this assertion and reports the first few mismatches. */
	check_count++;
	if (actual != expected) {
		if (failure_count < 20U) {
			printf("FAIL: %s: actual=%d expected=%d\n",
			       label,
			       actual,
			       expected);
		}

		failure_count++;
	}
}

/* Records one unsigned integer comparison. */
static void
check_uint(
	unsigned actual,
	unsigned expected,
	const char *label)
{
	/* Counts this assertion and reports the first few mismatches. */
	check_count++;
	if (actual != expected) {
		if (failure_count < 20U) {
			printf("FAIL: %s: actual=%u expected=%u\n",
			       label,
			       actual,
			       expected);
		}

		failure_count++;
	}
}

/* Records one 64-bit unsigned integer comparison. */
static void
check_u64(
	uint64_t actual,
	uint64_t expected,
	const char *label)
{
	/* Counts this assertion and reports the first few mismatches. */
	check_count++;
	if (actual != expected) {
		if (failure_count < 20U) {
			printf("FAIL: %s: actual=%llu expected=%llu\n",
			       label,
			       (unsigned long long)actual,
			       (unsigned long long)expected);
		}

		failure_count++;
	}
}

/* Records one pointer comparison. */
static void
check_ptr(
	const void *actual,
	const void *expected,
	const char *label)
{
	/* Counts this assertion and reports the first few mismatches. */
	check_count++;
	if (actual != expected) {
		if (failure_count < 20U) {
			printf("FAIL: %s: actual=%p expected=%p\n",
			       label,
			       actual,
			       expected);
		}

		failure_count++;
	}
}

/* Maps a pointer inside dfs_events[] back to its 0..3 index, or -1 if invalid. */
static int
event_index_of(
	const struct userfs_event *event)
{
	unsigned index;

	/* Finds which slot of dfs_events matches the returned pointer. */
	for (index = 0U; index < DFS_EVENT_COUNT; index++) {
		if (event == &dfs_events[index])
			return (int)index;
	}

	/* Reports an unrecognized event pointer. */
	return -1;
}

/* Rebuilds dfs_queue and dfs_events[] from a saved snapshot for DFS backtracking. */
static void
restore_snapshot(
	const struct sim_snapshot *snap)
{
	unsigned index;
	unsigned slot;
	struct userfs_event *ev;
	struct userfs_event *head;
	struct userfs_event *last;

	/* Resets the queue sentinels and header counters. */
	userfs_queue_init(&dfs_queue);
	dfs_queue.next_id = snap->next_id;
	dfs_queue.next_order = snap->next_order;
	dfs_queue.outstanding = snap->outstanding;

	/* Restores every event's scalar fields and clears list links. */
	for (index = 0U; index < DFS_EVENT_COUNT; index++) {
		ev = &dfs_events[index];
		ev->next = NULL;
		ev->previous = NULL;
		ev->req_next = NULL;
		ev->req_previous = NULL;
		ev->id = snap->meta[index].id;
		ev->order = snap->meta[index].order;
		ev->queued = snap->meta[index].queued;
		ev->state = snap->meta[index].state;
		ev->copy_abandoned = snap->meta[index].copy_abandoned;
		ev->copy_drained = snap->meta[index].copy_drained;
		ev->error = snap->meta[index].error;
	}

	/* Reconstructs waiting and waiting_req chains in exact saved order. */
	head = &dfs_queue.waiting;
	for (index = 0U; index < snap->waiting_len; index++) {
		slot = snap->waiting_order[index];
		ev = &dfs_events[slot];
		last = head->previous;
		ev->next = head;
		ev->previous = last;
		last->next = ev;
		head->previous = ev;
		if (ev->id != 0U) {
			ev->req_next = NULL;
			ev->req_previous = dfs_queue.waiting_req_tail;
			if (dfs_queue.waiting_req_tail != NULL) {
				dfs_queue.waiting_req_tail->req_next = ev;
			} else {
				dfs_queue.waiting_req_head = ev;
			}

			dfs_queue.waiting_req_tail = ev;
		} else {
			dfs_queue.waiting_notices++;
		}
	}

	/* Reconstructs copying and copying_req chains in exact saved order. */
	head = &dfs_queue.copying;
	for (index = 0U; index < snap->copying_len; index++) {
		slot = snap->copying_order[index];
		ev = &dfs_events[slot];
		last = head->previous;
		ev->next = head;
		ev->previous = last;
		last->next = ev;
		head->previous = ev;
		if (ev->id != 0U) {
			ev->req_next = NULL;
			ev->req_previous = dfs_queue.copying_req_tail;
			if (dfs_queue.copying_req_tail != NULL) {
				dfs_queue.copying_req_tail->req_next = ev;
			} else {
				dfs_queue.copying_req_head = ev;
			}

			dfs_queue.copying_req_tail = ev;
		} else {
			dfs_queue.copying_notices++;
		}
	}

	/* Reconstructs taken in exact saved order. */
	head = &dfs_queue.taken;
	for (index = 0U; index < snap->taken_len; index++) {
		slot = snap->taken_order[index];
		ev = &dfs_events[slot];
		last = head->previous;
		ev->next = head;
		ev->previous = last;
		last->next = ev;
		head->previous = ev;
	}
}

/* Captures the current live dfs_queue and dfs_events[] into a snapshot. */
static void
capture_snapshot(
	const struct sim_snapshot *prev,
	struct sim_snapshot *out)
{
	unsigned index;
	int slot;
	const struct userfs_event *ev;

	/* Copies shadow tracking counters from the previous snapshot. */
	*out = *prev;
	out->next_id = dfs_queue.next_id;
	out->next_order = dfs_queue.next_order;
	out->outstanding = dfs_queue.outstanding;
	out->waiting_len = 0U;
	out->copying_len = 0U;
	out->taken_len = 0U;

	/* Snapshots scalar fields of every event. */
	for (index = 0U; index < DFS_EVENT_COUNT; index++) {
		out->meta[index].id = dfs_events[index].id;
		out->meta[index].order = dfs_events[index].order;
		out->meta[index].queued = dfs_events[index].queued;
		out->meta[index].state = dfs_events[index].state;
		out->meta[index].copy_abandoned = dfs_events[index].copy_abandoned;
		out->meta[index].copy_drained = dfs_events[index].copy_drained;
		out->meta[index].error = dfs_events[index].error;
		if (out->meta[index].loc != SIM_LOC_UNUSED)
			out->meta[index].loc = SIM_LOC_RETIRED;
	}

	/* Walks waiting and verifies doubly-linked integrity while recording order. */
	for (ev = dfs_queue.waiting.next; ev != &dfs_queue.waiting; ev = ev->next) {
		slot = event_index_of(ev);
		check_int(slot >= 0, 1, "dfs waiting valid event");
		if (slot < 0 || out->waiting_len >= DFS_EVENT_COUNT)
			break;

		check_ptr(ev->next->previous, ev, "dfs waiting next->previous");
		check_ptr(ev->previous->next, ev, "dfs waiting previous->next");
		out->waiting_order[out->waiting_len] = (unsigned)slot;
		out->waiting_len++;
		out->meta[slot].loc = SIM_LOC_WAITING;
	}

	/* Walks copying and verifies doubly-linked integrity while recording order. */
	for (ev = dfs_queue.copying.next; ev != &dfs_queue.copying; ev = ev->next) {
		slot = event_index_of(ev);
		check_int(slot >= 0, 1, "dfs copying valid event");
		if (slot < 0 || out->copying_len >= DFS_EVENT_COUNT)
			break;

		check_ptr(ev->next->previous, ev, "dfs copying next->previous");
		check_ptr(ev->previous->next, ev, "dfs copying previous->next");
		out->copying_order[out->copying_len] = (unsigned)slot;
		out->copying_len++;
		out->meta[slot].loc = SIM_LOC_COPYING;
	}

	/* Walks taken and verifies doubly-linked integrity while recording order. */
	for (ev = dfs_queue.taken.next; ev != &dfs_queue.taken; ev = ev->next) {
		slot = event_index_of(ev);
		check_int(slot >= 0, 1, "dfs taken valid event");
		if (slot < 0 || out->taken_len >= DFS_EVENT_COUNT)
			break;

		check_ptr(ev->next->previous, ev, "dfs taken next->previous");
		check_ptr(ev->previous->next, ev, "dfs taken previous->next");
		out->taken_order[out->taken_len] = (unsigned)slot;
		out->taken_len++;
		out->meta[slot].loc = SIM_LOC_TAKEN;
	}
}

/* Verifies every queue invariant on the live dfs_queue against the snapshot. */
static void
verify_dfs_invariants(
	const struct sim_snapshot *snap)
{
	unsigned index;
	unsigned expected_outstanding;
	unsigned expected_has_waiting;
	unsigned expected_waiting_notices;
	unsigned expected_copying_notices;
	unsigned expected_has_notices;
	uint64_t expected_oldest;
	uint64_t order_diff;
	struct userfs_event *found;
	const struct userfs_event *req_cur;
	const struct userfs_event *req_prev;

	/* Computes expected outstanding and notice counts across waiting, copying and taken. */
	expected_outstanding = 0U;
	expected_waiting_notices = 0U;
	expected_copying_notices = 0U;
	for (index = 0U; index < DFS_EVENT_COUNT; index++) {
		if (snap->meta[index].loc == SIM_LOC_WAITING ||
		    snap->meta[index].loc == SIM_LOC_COPYING ||
		    snap->meta[index].loc == SIM_LOC_TAKEN) {
			if (snap->meta[index].is_notice == 0U) {
				expected_outstanding++;
			} else if (snap->meta[index].loc == SIM_LOC_WAITING) {
				expected_waiting_notices++;
			} else if (snap->meta[index].loc == SIM_LOC_COPYING) {
				expected_copying_notices++;
			}
		}

		/* Ensures no event was ever retired more than once. */
		check_int(snap->meta[index].retired_count <= 1U, 1, "dfs event retired at most once");

		/* Ensures notices and non-waiting/non-copying requests have NULL req links. */
		if (snap->meta[index].is_notice != 0U ||
		    (snap->meta[index].loc != SIM_LOC_WAITING &&
		     snap->meta[index].loc != SIM_LOC_COPYING)) {
			check_ptr(dfs_events[index].req_next, NULL, "dfs req_next NULL when unused");
			check_ptr(dfs_events[index].req_previous, NULL, "dfs req_previous NULL when unused");
		}

		/* Verifies find() visibility: only requests in taken are visible; COPYING/QUEUED/RETIRED return NULL. */
		if (snap->meta[index].is_notice == 0U && snap->meta[index].id != 0U) {
			found = userfs_queue_find(&dfs_queue, snap->meta[index].id);
			if (snap->meta[index].loc == SIM_LOC_TAKEN) {
				check_ptr(found, &dfs_events[index], "dfs find finds taken event");
			} else {
				check_ptr(found, NULL, "dfs find hides non-taken event");
			}
		}
	}

	/* Verifies waiting is strictly ordered by modular put sequence number. */
	for (index = 1U; index < snap->waiting_len; index++) {
		order_diff = snap->meta[snap->waiting_order[index]].order -
			     snap->meta[snap->waiting_order[index - 1U]].order;
		check_int(order_diff != 0U && order_diff < ((uint64_t)1U << 63),
			  1,
			  "dfs waiting strictly sorted by order");
	}

	/* Verifies waiting_req_head/tail matches the exact subsequence of waiting requests. */
	req_cur = dfs_queue.waiting_req_head;
	req_prev = NULL;
	for (index = 0U; index < snap->waiting_len; index++) {
		if (snap->meta[snap->waiting_order[index]].is_notice == 0U) {
			check_ptr(req_cur, &dfs_events[snap->waiting_order[index]], "dfs waiting_req matches waiting");
			if (req_cur != NULL) {
				check_ptr(req_cur->req_previous, req_prev, "dfs waiting_req previous link");
				req_prev = req_cur;
				req_cur = req_cur->req_next;
			}
		}
	}

	check_ptr(req_cur, NULL, "dfs waiting_req terminates at NULL");
	check_ptr(dfs_queue.waiting_req_tail, req_prev, "dfs waiting_req_tail matches last");

	/* Verifies copying_req_head/tail matches the exact subsequence of copying requests. */
	req_cur = dfs_queue.copying_req_head;
	req_prev = NULL;
	for (index = 0U; index < snap->copying_len; index++) {
		if (snap->meta[snap->copying_order[index]].is_notice == 0U) {
			check_ptr(req_cur, &dfs_events[snap->copying_order[index]], "dfs copying_req matches copying");
			if (req_cur != NULL) {
				check_ptr(req_cur->req_previous, req_prev, "dfs copying_req previous link");
				req_prev = req_cur;
				req_cur = req_cur->req_next;
			}
		}
	}

	check_ptr(req_cur, NULL, "dfs copying_req terminates at NULL");
	check_ptr(dfs_queue.copying_req_tail, req_prev, "dfs copying_req_tail matches last");

	/* Verifies outstanding and notice counts match live events. */
	check_uint(dfs_queue.outstanding, expected_outstanding, "dfs outstanding matches live requests");
	check_uint(dfs_queue.waiting_notices, expected_waiting_notices, "dfs waiting_notices matches");
	check_uint(dfs_queue.copying_notices, expected_copying_notices, "dfs copying_notices matches");

	/* Verifies has_waiting matches waiting_len > 0. */
	expected_has_waiting = 0U;
	if (snap->waiting_len > 0U)
		expected_has_waiting = 1U;

	check_int(userfs_queue_has_waiting(&dfs_queue), (int)expected_has_waiting, "dfs has_waiting");

	/* Verifies has_notices matches whether any notice is in waiting or copying. */
	expected_has_notices = 0U;
	if (expected_waiting_notices > 0U || expected_copying_notices > 0U)
		expected_has_notices = 1U;

	check_int(userfs_queue_has_notices(&dfs_queue), (int)expected_has_notices, "dfs has_notices");

	/* Verifies oldest returns the queued timestamp of the first waiting request, or UINT64_MAX. */
	expected_oldest = UINT64_MAX;
	for (index = 0U; index < snap->waiting_len; index++) {
		if (snap->meta[snap->waiting_order[index]].is_notice == 0U) {
			expected_oldest = snap->meta[snap->waiting_order[index]].queued;
			break;
		}
	}

	check_u64(userfs_queue_oldest(&dfs_queue), expected_oldest, "dfs oldest");
}

/* Drains all remaining events at a DFS leaf and verifies every queued event terminates exactly once. */
static void
verify_dfs_teardown(
	const struct sim_snapshot *snap)
{
	unsigned retired[DFS_EVENT_COUNT];
	unsigned index;
	unsigned slot;
	int idx;
	int rc;
	struct userfs_event *ev;

	/* Restores the leaf state before running a destructive teardown check. */
	restore_snapshot(snap);
	for (index = 0U; index < DFS_EVENT_COUNT; index++)
		retired[index] = snap->meta[index].retired_count;

	/* Drains all waiting and taken events and marks copying events copy_drained. */
	for (;;) {
		ev = userfs_queue_drain(&dfs_queue);
		if (ev == NULL)
			break;

		idx = event_index_of(ev);
		check_int(idx >= 0, 1, "teardown drain valid event");
		if (idx >= 0)
			retired[idx]++;
	}

	/* Finishes every remaining event that was in copying when drain ran. */
	for (index = 0U; index < snap->copying_len; index++) {
		slot = snap->copying_order[index];
		ev = &dfs_events[slot];
		rc = userfs_queue_finish_take(&dfs_queue, ev);
		if (snap->meta[slot].is_notice != 0U) {
			check_int(rc, 0, "teardown copying notice finish_take");
		} else if (ev->state == USERFS_EVENT_ABANDONED) {
			check_int(rc, 2, "teardown copying abandoned finish_take");
		} else {
			check_int(rc, 1, "teardown copying drained finish_take");
		}

		retired[slot]++;
	}

	/* Verifies the queue is completely empty and every put event retired exactly once. */
	check_uint(dfs_queue.outstanding, 0U, "teardown outstanding == 0");
	check_int(userfs_queue_has_waiting(&dfs_queue), 0, "teardown waiting empty");
	check_ptr(userfs_queue_take(&dfs_queue), NULL, "teardown take NULL");
	for (index = 0U; index < DFS_EVENT_COUNT; index++) {
		if (snap->meta[index].loc != SIM_LOC_UNUSED)
			check_uint(retired[index], 1U, "teardown retired exactly once");
	}
}

/* Recursively explores all valid operation sequences up to DFS_MAX_DEPTH. */
static void
dfs_explore(
	const struct sim_snapshot *snap,
	unsigned depth)
{
	struct sim_snapshot next;
	unsigned index;
	unsigned slot;
	unsigned next_unused_req;
	unsigned has_waiting_or_taken_req;
	unsigned has_unmarked_copying;
	unsigned has_unmarked_copying_req;
	int rc;
	int idx;
	int expected_rc;
	struct userfs_event *ev;

	/* Counts this visited state and verifies teardown at maximum depth. */
	dfs_states_visited++;
	if (depth >= DFS_MAX_DEPTH) {
		verify_dfs_teardown(snap);
		return;
	}

	/* Action 1: put_request on the lowest-numbered unused request (symmetry breaking). */
	next_unused_req = DFS_REQ_COUNT;
	for (index = 0U; index < DFS_REQ_COUNT; index++) {
		if (snap->meta[index].loc == SIM_LOC_UNUSED) {
			next_unused_req = index;
			break;
		}
	}

	if (next_unused_req < DFS_REQ_COUNT) {
		restore_snapshot(snap);
		rc = userfs_queue_put_request(&dfs_queue, &dfs_events[next_unused_req], snap->clock_ms + 10U);
		check_int(rc, 0, "dfs put_request");
		capture_snapshot(snap, &next);
		next.clock_ms = snap->clock_ms + 10U;
		next.meta[next_unused_req].loc = SIM_LOC_WAITING;
		verify_dfs_invariants(&next);
		dfs_explore(&next, depth + 1U);
	}

	/* Action 2: put_notice when the single notice has not been queued yet. */
	if (snap->meta[DFS_NOTICE_INDEX].loc == SIM_LOC_UNUSED) {
		restore_snapshot(snap);
		userfs_queue_put_notice(&dfs_queue, &dfs_events[DFS_NOTICE_INDEX], snap->clock_ms + 10U);
		capture_snapshot(snap, &next);
		next.clock_ms = snap->clock_ms + 10U;
		next.meta[DFS_NOTICE_INDEX].loc = SIM_LOC_WAITING;
		verify_dfs_invariants(&next);
		dfs_explore(&next, depth + 1U);
	}

	/* Action 3: take the head of waiting into copying. */
	if (snap->waiting_len > 0U) {
		restore_snapshot(snap);
		ev = userfs_queue_take(&dfs_queue);
		check_ptr(ev, &dfs_events[snap->waiting_order[0]], "dfs take returns waiting head");
		check_int((int)ev->state, (int)USERFS_EVENT_COPYING, "dfs take sets COPYING");
		check_uint(ev->copy_abandoned, 0U, "dfs take clears copy_abandoned");
		check_uint(ev->copy_drained, 0U, "dfs take clears copy_drained");
		capture_snapshot(snap, &next);
		verify_dfs_invariants(&next);
		dfs_explore(&next, depth + 1U);
	}

	/* Actions 4 & 5: finish_take and untake for each event currently in copying. */
	for (index = 0U; index < snap->copying_len; index++) {
		slot = snap->copying_order[index];

		/* Action 4: finish_take (successful copyout). */
		restore_snapshot(snap);
		rc = userfs_queue_finish_take(&dfs_queue, &dfs_events[slot]);
		capture_snapshot(snap, &next);
		if (snap->meta[slot].is_notice != 0U) {
			check_int(rc, 0, "dfs finish_take notice rc");
			check_int((int)next.meta[slot].state, (int)USERFS_EVENT_IDLE, "dfs finish_take notice IDLE");
			next.meta[slot].retired_count++;
		} else if (snap->meta[slot].copy_drained != 0U) {
			if (snap->meta[slot].copy_abandoned != 0U) {
				check_int(rc, 2, "dfs finish_take drained+abandoned rc");
				check_int((int)next.meta[slot].state, (int)USERFS_EVENT_ABANDONED, "dfs finish_take drained+abandoned state");
			} else {
				check_int(rc, 1, "dfs finish_take drained rc");
				check_int((int)next.meta[slot].state, (int)USERFS_EVENT_DONE, "dfs finish_take drained DONE");
				check_int(next.meta[slot].error, EIO, "dfs finish_take drained EIO");
			}

			next.meta[slot].retired_count++;
		} else if (snap->meta[slot].copy_abandoned != 0U) {
			check_int(rc, 0, "dfs finish_take abandoned rc");
			check_int((int)next.meta[slot].state, (int)USERFS_EVENT_ABANDONED, "dfs finish_take abandoned state");
			check_int((int)next.meta[slot].loc, (int)SIM_LOC_TAKEN, "dfs finish_take abandoned in taken");
		} else {
			check_int(rc, 0, "dfs finish_take live rc");
			check_int((int)next.meta[slot].state, (int)USERFS_EVENT_DELIVERED, "dfs finish_take DELIVERED");
			check_int((int)next.meta[slot].loc, (int)SIM_LOC_TAKEN, "dfs finish_take in taken");
		}

		verify_dfs_invariants(&next);
		dfs_explore(&next, depth + 1U);

		/* Action 5: untake (copyout EFAULT). */
		restore_snapshot(snap);
		rc = userfs_queue_untake(&dfs_queue, &dfs_events[slot]);
		capture_snapshot(snap, &next);
		if (snap->meta[slot].is_notice != 0U) {
			if (snap->meta[slot].copy_drained != 0U) {
				check_int(rc, 2, "dfs untake drained notice rc");
				check_int((int)next.meta[slot].state, (int)USERFS_EVENT_IDLE, "dfs untake drained notice IDLE");
				next.meta[slot].retired_count++;
			} else {
				check_int(rc, 0, "dfs untake live notice rc");
				check_int((int)next.meta[slot].state, (int)USERFS_EVENT_QUEUED, "dfs untake notice QUEUED");
				check_int((int)next.meta[slot].loc, (int)SIM_LOC_WAITING, "dfs untake notice returned to waiting");
			}
		} else if (snap->meta[slot].copy_drained != 0U) {
			if (snap->meta[slot].copy_abandoned != 0U) {
				check_int(rc, 2, "dfs untake drained+abandoned rc");
				check_int((int)next.meta[slot].state, (int)USERFS_EVENT_IDLE, "dfs untake drained+abandoned IDLE");
			} else {
				check_int(rc, 1, "dfs untake drained rc");
				check_int((int)next.meta[slot].state, (int)USERFS_EVENT_DONE, "dfs untake drained DONE");
				check_int(next.meta[slot].error, EIO, "dfs untake drained EIO");
			}

			next.meta[slot].retired_count++;
		} else if (snap->meta[slot].copy_abandoned != 0U) {
			check_int(rc, 2, "dfs untake abandoned rc");
			check_int((int)next.meta[slot].state, (int)USERFS_EVENT_IDLE, "dfs untake abandoned IDLE");
			next.meta[slot].retired_count++;
		} else {
			check_int(rc, 0, "dfs untake live req rc");
			check_int((int)next.meta[slot].state, (int)USERFS_EVENT_QUEUED, "dfs untake live req QUEUED");
			check_int((int)next.meta[slot].loc, (int)SIM_LOC_WAITING, "dfs untake req returned to waiting");
			check_u64(next.meta[slot].queued, snap->meta[slot].queued, "dfs untake preserves queued");
		}

		verify_dfs_invariants(&next);
		dfs_explore(&next, depth + 1U);
	}

	/* Action 6: finish (REPLY) for each request in taken. */
	for (index = 0U; index < snap->taken_len; index++) {
		slot = snap->taken_order[index];
		restore_snapshot(snap);
		ev = userfs_queue_find(&dfs_queue, snap->meta[slot].id);
		check_ptr(ev, &dfs_events[slot], "dfs find before finish");
		rc = userfs_queue_finish(&dfs_queue, ev, ENOENT);
		expected_rc = 0;
		if (snap->meta[slot].state == USERFS_EVENT_ABANDONED)
			expected_rc = 1;

		check_int(rc, expected_rc, "dfs finish rc");
		check_ptr(userfs_queue_find(&dfs_queue, snap->meta[slot].id), NULL, "dfs second find after finish is NULL");
		capture_snapshot(snap, &next);
		next.meta[slot].retired_count++;
		if (expected_rc == 0) {
			check_int((int)next.meta[slot].state, (int)USERFS_EVENT_DONE, "dfs finish DELIVERED -> DONE");
			check_int(next.meta[slot].error, ENOENT, "dfs finish stores error");
		} else {
			check_int((int)next.meta[slot].state, (int)USERFS_EVENT_ABANDONED, "dfs finish ABANDONED stays ABANDONED");
		}

		verify_dfs_invariants(&next);
		dfs_explore(&next, depth + 1U);
	}

	/* Action 7: abandon for each request in QUEUED, COPYING (unmarked), DELIVERED, or DONE (once). */
	for (index = 0U; index < DFS_REQ_COUNT; index++) {
		if (snap->meta[index].loc == SIM_LOC_WAITING) {
			restore_snapshot(snap);
			rc = userfs_queue_abandon(&dfs_queue, &dfs_events[index]);
			check_int(rc, 1, "dfs abandon QUEUED returns 1");
			capture_snapshot(snap, &next);
			check_int((int)next.meta[index].state, (int)USERFS_EVENT_IDLE, "dfs abandon QUEUED -> IDLE");
			next.meta[index].retired_count++;
			verify_dfs_invariants(&next);
			dfs_explore(&next, depth + 1U);
		} else if (snap->meta[index].loc == SIM_LOC_COPYING && snap->meta[index].copy_abandoned == 0U) {
			restore_snapshot(snap);
			rc = userfs_queue_abandon(&dfs_queue, &dfs_events[index]);
			check_int(rc, 0, "dfs abandon COPYING returns 0");
			capture_snapshot(snap, &next);
			check_int((int)next.meta[index].loc, (int)SIM_LOC_COPYING, "dfs abandon COPYING stays in copying");
			check_int((int)next.meta[index].state, (int)USERFS_EVENT_COPYING, "dfs abandon COPYING state unchanged");
			check_uint(next.meta[index].copy_abandoned, 1U, "dfs abandon COPYING sets flag");
			verify_dfs_invariants(&next);
			dfs_explore(&next, depth + 1U);
		} else if (snap->meta[index].loc == SIM_LOC_TAKEN && snap->meta[index].state == USERFS_EVENT_DELIVERED) {
			restore_snapshot(snap);
			rc = userfs_queue_abandon(&dfs_queue, &dfs_events[index]);
			check_int(rc, 0, "dfs abandon DELIVERED returns 0");
			capture_snapshot(snap, &next);
			check_int((int)next.meta[index].loc, (int)SIM_LOC_TAKEN, "dfs abandon DELIVERED stays in taken");
			check_int((int)next.meta[index].state, (int)USERFS_EVENT_ABANDONED, "dfs abandon DELIVERED -> ABANDONED");
			verify_dfs_invariants(&next);
			dfs_explore(&next, depth + 1U);
		} else if (snap->meta[index].loc == SIM_LOC_RETIRED &&
			   snap->meta[index].state == USERFS_EVENT_DONE &&
			   snap->meta[index].done_abandoned == 0U) {
			restore_snapshot(snap);
			rc = userfs_queue_abandon(&dfs_queue, &dfs_events[index]);
			check_int(rc, 2, "dfs abandon DONE returns 2");
			capture_snapshot(snap, &next);
			next.meta[index].done_abandoned = 1U;
			verify_dfs_invariants(&next);
			dfs_explore(&next, depth + 1U);
		}
	}

	/* Determines whether drain or drain_requests can make observable progress. */
	has_waiting_or_taken_req = 0U;
	has_unmarked_copying = 0U;
	has_unmarked_copying_req = 0U;
	for (index = 0U; index < snap->waiting_len; index++) {
		if (snap->meta[snap->waiting_order[index]].is_notice == 0U)
			has_waiting_or_taken_req = 1U;
	}

	if (snap->taken_len > 0U)
		has_waiting_or_taken_req = 1U;

	for (index = 0U; index < snap->copying_len; index++) {
		slot = snap->copying_order[index];
		if (snap->meta[slot].copy_drained == 0U) {
			has_unmarked_copying = 1U;
			if (snap->meta[slot].is_notice == 0U)
				has_unmarked_copying_req = 1U;
		}
	}

	/* Action 8: one step of userfs_queue_drain(). */
	if (snap->waiting_len > 0U || snap->taken_len > 0U || has_unmarked_copying != 0U) {
		restore_snapshot(snap);
		ev = userfs_queue_drain(&dfs_queue);
		capture_snapshot(snap, &next);
		if (snap->waiting_len > 0U || snap->taken_len > 0U) {
			idx = event_index_of(ev);
			check_int(idx >= 0, 1, "dfs drain pops event");
			if (idx >= 0) {
				next.meta[idx].retired_count++;
				if (snap->meta[idx].is_notice != 0U) {
					check_int((int)next.meta[idx].state, (int)USERFS_EVENT_IDLE, "dfs drain notice -> IDLE");
				} else if (snap->meta[idx].state == USERFS_EVENT_ABANDONED) {
					check_int((int)next.meta[idx].state, (int)USERFS_EVENT_ABANDONED, "dfs drain ABANDONED unchanged");
				} else {
					check_int((int)next.meta[idx].state, (int)USERFS_EVENT_DONE, "dfs drain req -> DONE");
					check_int(next.meta[idx].error, EIO, "dfs drain req error EIO");
				}
			}
		} else {
			check_ptr(ev, NULL, "dfs drain marks copying only");
		}

		/* Ensures every copying event stayed in copying with copy_drained == 1. */
		check_uint(next.copying_len, snap->copying_len, "dfs drain does not unlink copying");
		for (index = 0U; index < next.copying_len; index++)
			check_uint(next.meta[next.copying_order[index]].copy_drained, 1U, "dfs drain marks copying");

		verify_dfs_invariants(&next);
		dfs_explore(&next, depth + 1U);
	}

	/* Action 9: one step of userfs_queue_drain_requests(). */
	if (has_waiting_or_taken_req != 0U || has_unmarked_copying_req != 0U) {
		restore_snapshot(snap);
		ev = userfs_queue_drain_requests(&dfs_queue);
		capture_snapshot(snap, &next);
		if (has_waiting_or_taken_req != 0U) {
			idx = event_index_of(ev);
			check_int(idx >= 0, 1, "dfs drain_requests pops request");
			if (idx >= 0) {
				check_uint(snap->meta[idx].is_notice, 0U, "dfs drain_requests never pops notice");
				next.meta[idx].retired_count++;
			}
		} else {
			check_ptr(ev, NULL, "dfs drain_requests marks copying reqs only");
		}

		/* Ensures notices in waiting stay in waiting and notices in copying stay unmarked. */
		if (snap->meta[DFS_NOTICE_INDEX].loc == SIM_LOC_WAITING)
			check_int((int)next.meta[DFS_NOTICE_INDEX].loc, (int)SIM_LOC_WAITING, "dfs drain_requests preserves waiting notice");

		if (snap->meta[DFS_NOTICE_INDEX].loc == SIM_LOC_COPYING) {
			check_uint(next.meta[DFS_NOTICE_INDEX].copy_drained,
				   snap->meta[DFS_NOTICE_INDEX].copy_drained,
				   "dfs drain_requests leaves copying notice unmarked");
		}

		verify_dfs_invariants(&next);
		dfs_explore(&next, depth + 1U);
	}
}

/* Exercises all single-event transitions including COPYING isolation and abandon/finish races. */
static void
test_transitions_and_copying(void)
{
	struct userfs_queue queue;
	struct userfs_event req1;
	struct userfs_event req2;
	struct userfs_event notice;
	struct userfs_event *ev;
	int rc;

	/* Initializes queue and verifies empty queries. */
	userfs_queue_init(&queue);
	check_uint(queue.outstanding, 0U, "init outstanding == 0");
	check_int(userfs_queue_has_waiting(&queue), 0, "init has_waiting == 0");
	check_u64(userfs_queue_oldest(&queue), UINT64_MAX, "init oldest == UINT64_MAX");
	check_ptr(userfs_queue_take(&queue), NULL, "init take == NULL");

	/* Enqueues a request, verifies COPYING hides it from find(), then completes normally. */
	rc = userfs_queue_put_request(&queue, &req1, 100U);
	check_int(rc, 0, "put req1");
	check_u64(req1.id, 1U, "req1 id == 1");
	check_int((int)req1.state, (int)USERFS_EVENT_QUEUED, "req1 QUEUED");
	check_uint(queue.outstanding, 1U, "outstanding == 1");
	check_ptr(userfs_queue_find(&queue, req1.id), NULL, "find while QUEUED is NULL");

	ev = userfs_queue_take(&queue);
	check_ptr(ev, &req1, "take req1");
	check_int((int)req1.state, (int)USERFS_EVENT_COPYING, "req1 COPYING");
	check_ptr(userfs_queue_find(&queue, req1.id), NULL, "find while COPYING is NULL");
	check_uint(queue.outstanding, 1U, "outstanding stays 1 in COPYING");

	rc = userfs_queue_finish_take(&queue, &req1);
	check_int(rc, 0, "finish_take req1");
	check_int((int)req1.state, (int)USERFS_EVENT_DELIVERED, "req1 DELIVERED");
	check_ptr(userfs_queue_find(&queue, req1.id), &req1, "find while DELIVERED finds req1");

	rc = userfs_queue_finish(&queue, &req1, EACCES);
	check_int(rc, 0, "finish DELIVERED returns 0");
	check_int((int)req1.state, (int)USERFS_EVENT_DONE, "req1 DONE");
	check_int(req1.error, EACCES, "req1 error EACCES");
	check_uint(queue.outstanding, 0U, "outstanding returns to 0");
	check_ptr(userfs_queue_find(&queue, req1.id), NULL, "second find after finish is NULL");
	check_int(userfs_queue_abandon(&queue, &req1), 2, "abandon DONE returns 2");

	/* Enqueues req2, abandons while COPYING, finishes copyout into ABANDONED, then finishes late reply. */
	rc = userfs_queue_put_request(&queue, &req2, 200U);
	check_int(rc, 0, "put req2");
	ev = userfs_queue_take(&queue);
	check_ptr(ev, &req2, "take req2");
	rc = userfs_queue_abandon(&queue, &req2);
	check_int(rc, 0, "abandon COPYING returns 0");
	check_int((int)req2.state, (int)USERFS_EVENT_COPYING, "abandon COPYING keeps state");
	check_uint(req2.copy_abandoned, 1U, "abandon COPYING sets copy_abandoned");
	check_uint(queue.outstanding, 1U, "abandon COPYING keeps outstanding");

	rc = userfs_queue_finish_take(&queue, &req2);
	check_int(rc, 0, "finish_take abandoned req2 returns 0");
	check_int((int)req2.state, (int)USERFS_EVENT_ABANDONED, "req2 becomes ABANDONED");
	check_ptr(userfs_queue_find(&queue, req2.id), &req2, "find finds ABANDONED req2");
	check_uint(queue.outstanding, 1U, "ABANDONED stays counted");

	rc = userfs_queue_finish(&queue, &req2, 0);
	check_int(rc, 1, "finish ABANDONED returns 1");
	check_uint(queue.outstanding, 0U, "finish ABANDONED decrements outstanding");
	check_ptr(userfs_queue_find(&queue, req2.id), NULL, "find after ABANDONED finish is NULL");

	/* Enqueues a notice, confirms it does not affect outstanding or oldest, and completes via finish_take. */
	userfs_queue_put_notice(&queue, &notice, 300U);
	check_u64(notice.id, 0U, "notice id == 0");
	check_uint(queue.outstanding, 0U, "notice does not increment outstanding");
	check_int(userfs_queue_has_waiting(&queue), 1, "notice sets has_waiting");
	check_u64(userfs_queue_oldest(&queue), UINT64_MAX, "oldest ignores notice");
	ev = userfs_queue_take(&queue);
	check_ptr(ev, &notice, "take notice");
	rc = userfs_queue_finish_take(&queue, &notice);
	check_int(rc, 0, "finish_take notice returns 0");
	check_int((int)notice.state, (int)USERFS_EVENT_IDLE, "notice becomes IDLE");
}

/* Verifies untake restores both requests and notices to the head of waiting and preserves timestamps. */
static void
test_untake_and_ordering(void)
{
	struct userfs_queue queue;
	struct userfs_event req1;
	struct userfs_event req2;
	struct userfs_event req_a;
	struct userfs_event req_b;
	struct userfs_event req_c;
	struct userfs_event notice;
	struct userfs_event notice1;
	struct userfs_event notice2;
	struct userfs_event *ev;
	int rc;

	/* Queues [notice, req1, req2], takes notice, untakes notice, and verifies notice stays first. */
	userfs_queue_init(&queue);
	userfs_queue_put_notice(&queue, &notice, 10U);
	check_int(userfs_queue_put_request(&queue, &req1, 20U), 0, "put req1");
	check_int(userfs_queue_put_request(&queue, &req2, 30U), 0, "put req2");
	check_u64(userfs_queue_oldest(&queue), 20U, "oldest skips leading notice");

	ev = userfs_queue_take(&queue);
	check_ptr(ev, &notice, "take returns notice first");
	rc = userfs_queue_untake(&queue, &notice);
	check_int(rc, 0, "untake notice returns 0");
	check_int((int)notice.state, (int)USERFS_EVENT_QUEUED, "untake notice QUEUED");

	/* Next take must return notice again, not req1. */
	ev = userfs_queue_take(&queue);
	check_ptr(ev, &notice, "untaken notice stays at head");
	check_int(userfs_queue_finish_take(&queue, &notice), 0, "finish_take notice");

	/* Takes req1, untakes req1, and verifies req1 stays ahead of req2 with queued == 20. */
	ev = userfs_queue_take(&queue);
	check_ptr(ev, &req1, "take returns req1");
	check_u64(userfs_queue_oldest(&queue), 30U, "oldest is req2 while req1 copying");
	rc = userfs_queue_untake(&queue, &req1);
	check_int(rc, 0, "untake req1 returns 0");
	check_u64(userfs_queue_oldest(&queue), 20U, "untake req1 restores head and timestamp");
	ev = userfs_queue_take(&queue);
	check_ptr(ev, &req1, "untaken req1 comes back before req2");

	/* Abandons req1 while COPYING and untakes: returns 2 (IDLE) and decrements outstanding. */
	check_int(userfs_queue_abandon(&queue, &req1), 0, "abandon req1 in COPYING");
	rc = userfs_queue_untake(&queue, &req1);
	check_int(rc, 2, "untake abandoned COPYING req returns 2");
	check_int((int)req1.state, (int)USERFS_EVENT_IDLE, "untake abandoned req -> IDLE");
	check_uint(queue.outstanding, 1U, "only req2 remains outstanding");

	/* Finishes req2 cleanly. */
	ev = userfs_queue_take(&queue);
	check_ptr(ev, &req2, "take req2");
	check_int(userfs_queue_finish_take(&queue, &req2), 0, "finish_take req2");
	check_int(userfs_queue_finish(&queue, &req2, 0), 0, "finish req2");
	check_uint(queue.outstanding, 0U, "all cleared");

	/*
	 * Two concurrent RECEIVE threads take A then B, then untake A then B:
	 * put order [A, B, C] and oldest timestamp (100) must be preserved.
	 */
	userfs_queue_init(&queue);
	check_int(userfs_queue_put_request(&queue, &req_a, 100U), 0, "put A");
	check_int(userfs_queue_put_request(&queue, &req_b, 200U), 0, "put B");
	check_int(userfs_queue_put_request(&queue, &req_c, 300U), 0, "put C");
	check_ptr(userfs_queue_take(&queue), &req_a, "concurrent take A");
	check_ptr(userfs_queue_take(&queue), &req_b, "concurrent take B");
	check_u64(userfs_queue_oldest(&queue), 300U, "oldest is C while A and B copying");

	check_int(userfs_queue_untake(&queue, &req_a), 0, "untake A first");
	check_u64(userfs_queue_oldest(&queue), 100U, "oldest returns to A (100)");
	check_int(userfs_queue_untake(&queue, &req_b), 0, "untake B second");
	check_u64(userfs_queue_oldest(&queue), 100U, "oldest stays A (100) after untake B");

	check_ptr(userfs_queue_take(&queue), &req_a, "re-take returns A before B");
	check_u64(userfs_queue_oldest(&queue), 200U, "oldest advances to B (200)");
	check_ptr(userfs_queue_take(&queue), &req_b, "re-take returns B before C");
	check_u64(userfs_queue_oldest(&queue), 300U, "oldest advances to C (300)");
	check_ptr(userfs_queue_take(&queue), &req_c, "re-take returns C last");
	check_u64(userfs_queue_oldest(&queue), UINT64_MAX, "oldest UINT64_MAX when waiting empty");
	check_int(userfs_queue_finish_take(&queue, &req_a), 0, "finish_take A");
	check_int(userfs_queue_finish_take(&queue, &req_b), 0, "finish_take B");
	check_int(userfs_queue_finish_take(&queue, &req_c), 0, "finish_take C");
	check_int(userfs_queue_finish(&queue, &req_a, 0), 0, "finish A");
	check_int(userfs_queue_finish(&queue, &req_b, 0), 0, "finish B");
	check_int(userfs_queue_finish(&queue, &req_c, 0), 0, "finish C");

	/* Mixed notices and requests untaken in scrambled order restore exact FIFO order. */
	userfs_queue_init(&queue);
	userfs_queue_put_notice(&queue, &notice1, 10U);
	check_int(userfs_queue_put_request(&queue, &req_a, 20U), 0, "mixed put A");
	userfs_queue_put_notice(&queue, &notice2, 30U);
	check_int(userfs_queue_put_request(&queue, &req_b, 40U), 0, "mixed put B");
	check_ptr(userfs_queue_take(&queue), &notice1, "mixed take N1");
	check_ptr(userfs_queue_take(&queue), &req_a, "mixed take A");
	check_ptr(userfs_queue_take(&queue), &notice2, "mixed take N2");
	check_ptr(userfs_queue_take(&queue), &req_b, "mixed take B");
	check_int(userfs_queue_untake(&queue, &notice1), 0, "mixed untake N1");
	check_u64(userfs_queue_oldest(&queue), UINT64_MAX, "mixed oldest still empty after N1");
	check_int(userfs_queue_untake(&queue, &req_b), 0, "mixed untake B");
	check_u64(userfs_queue_oldest(&queue), 40U, "mixed oldest is B (40)");
	check_int(userfs_queue_untake(&queue, &req_a), 0, "mixed untake A");
	check_u64(userfs_queue_oldest(&queue), 20U, "mixed oldest moves to A (20)");
	check_int(userfs_queue_untake(&queue, &notice2), 0, "mixed untake N2");
	check_u64(userfs_queue_oldest(&queue), 20U, "mixed oldest stays A (20)");
	check_ptr(userfs_queue_take(&queue), &notice1, "mixed FIFO restores N1");
	check_ptr(userfs_queue_take(&queue), &req_a, "mixed FIFO restores A");
	check_ptr(userfs_queue_take(&queue), &notice2, "mixed FIFO restores N2");
	check_ptr(userfs_queue_take(&queue), &req_b, "mixed FIFO restores B");
	check_int(userfs_queue_finish_take(&queue, &notice1), 0, "mixed finish_take N1");
	check_int(userfs_queue_finish_take(&queue, &req_a), 0, "mixed finish_take A");
	check_int(userfs_queue_finish_take(&queue, &notice2), 0, "mixed finish_take N2");
	check_int(userfs_queue_finish_take(&queue, &req_b), 0, "mixed finish_take B");
	check_int(userfs_queue_finish(&queue, &req_a, 0), 0, "mixed finish A");
	check_int(userfs_queue_finish(&queue, &req_b, 0), 0, "mixed finish B");

	/* Sequence wrap-around across UINT64_MAX -> 0 -> 1 preserves put order on untake. */
	userfs_queue_init(&queue);
	queue.next_order = UINT64_MAX - 1U;
	check_int(userfs_queue_put_request(&queue, &req_a, 1000U), 0, "wrap put A");
	check_int(userfs_queue_put_request(&queue, &req_b, 2000U), 0, "wrap put B");
	userfs_queue_put_notice(&queue, &notice1, 2500U);
	check_int(userfs_queue_put_request(&queue, &req_c, 3000U), 0, "wrap put C");
	check_u64(req_a.order, UINT64_MAX - 1U, "wrap A order MAX-1");
	check_u64(req_b.order, UINT64_MAX, "wrap B order MAX");
	check_u64(notice1.order, 0U, "wrap N1 order 0");
	check_u64(req_c.order, 1U, "wrap C order 1");

	check_ptr(userfs_queue_take(&queue), &req_a, "wrap take A");
	check_ptr(userfs_queue_take(&queue), &req_b, "wrap take B");
	check_ptr(userfs_queue_take(&queue), &notice1, "wrap take N1");
	check_ptr(userfs_queue_take(&queue), &req_c, "wrap take C");
	check_int(userfs_queue_untake(&queue, &req_a), 0, "wrap untake A");
	check_int(userfs_queue_untake(&queue, &req_b), 0, "wrap untake B");
	check_int(userfs_queue_untake(&queue, &notice1), 0, "wrap untake N1");
	check_int(userfs_queue_untake(&queue, &req_c), 0, "wrap untake C");
	check_u64(userfs_queue_oldest(&queue), 1000U, "wrap oldest is A (1000)");
	check_ptr(userfs_queue_take(&queue), &req_a, "wrap order restores A");
	check_ptr(userfs_queue_take(&queue), &req_b, "wrap order restores B");
	check_ptr(userfs_queue_take(&queue), &notice1, "wrap order restores N1");
	check_ptr(userfs_queue_take(&queue), &req_c, "wrap order restores C");

	/* Also tests scrambled untake across wrap boundary (C, A, N1, B). */
	check_int(userfs_queue_untake(&queue, &req_c), 0, "wrap scrambled untake C");
	check_u64(userfs_queue_oldest(&queue), 3000U, "wrap scrambled oldest C");
	check_int(userfs_queue_untake(&queue, &req_a), 0, "wrap scrambled untake A");
	check_u64(userfs_queue_oldest(&queue), 1000U, "wrap scrambled oldest A");
	check_int(userfs_queue_untake(&queue, &notice1), 0, "wrap scrambled untake N1");
	check_int(userfs_queue_untake(&queue, &req_b), 0, "wrap scrambled untake B");
	check_u64(userfs_queue_oldest(&queue), 1000U, "wrap scrambled oldest stays A");
	check_ptr(userfs_queue_take(&queue), &req_a, "wrap scrambled take A");
	check_ptr(userfs_queue_take(&queue), &req_b, "wrap scrambled take B");
	check_ptr(userfs_queue_take(&queue), &notice1, "wrap scrambled take N1");
	check_ptr(userfs_queue_take(&queue), &req_c, "wrap scrambled take C");
	while (userfs_queue_drain(&queue) != NULL)
		;
	check_int(userfs_queue_finish_take(&queue, &req_a), 1, "wrap finish_take drained A");
	check_int(userfs_queue_finish_take(&queue, &req_b), 1, "wrap finish_take drained B");
	check_int(userfs_queue_finish_take(&queue, &notice1), 0, "wrap finish_take N1");
	check_int(userfs_queue_finish_take(&queue, &req_c), 1, "wrap finish_take drained C");

	/* Sign-bit wrap boundary (0x7fffffffffffffff -> 0x8000000000000000). */
	userfs_queue_init(&queue);
	queue.next_order = ((uint64_t)1U << 63) - 1U;
	check_int(userfs_queue_put_request(&queue, &req_a, 500U), 0, "half-wrap put A");
	check_int(userfs_queue_put_request(&queue, &req_b, 600U), 0, "half-wrap put B");
	check_ptr(userfs_queue_take(&queue), &req_a, "half-wrap take A");
	check_ptr(userfs_queue_take(&queue), &req_b, "half-wrap take B");
	check_int(userfs_queue_untake(&queue, &req_a), 0, "half-wrap untake A");
	check_int(userfs_queue_untake(&queue, &req_b), 0, "half-wrap untake B");
	check_u64(userfs_queue_oldest(&queue), 500U, "half-wrap oldest A");
	check_ptr(userfs_queue_take(&queue), &req_a, "half-wrap take A first");
	check_ptr(userfs_queue_take(&queue), &req_b, "half-wrap take B second");
	check_int(userfs_queue_finish_take(&queue, &req_a), 0, "half-wrap finish_take A");
	check_int(userfs_queue_finish_take(&queue, &req_b), 0, "half-wrap finish_take B");
	check_int(userfs_queue_finish(&queue, &req_a, 0), 0, "half-wrap finish A");
	check_int(userfs_queue_finish(&queue, &req_b, 0), 0, "half-wrap finish B");
}

/* Verifies drain vs drain_requests across waiting, copying and taken requests and notices. */
static void
test_drain_and_drain_requests(void)
{
	struct userfs_queue queue;
	struct userfs_event req_deliv;
	struct userfs_event req_aband;
	struct userfs_event req_copy;
	struct userfs_event req_wait;
	struct userfs_event notice_copy;
	struct userfs_event notice_wait;
	struct userfs_event *ev;
	int rc;

	/* Builds a queue containing requests and notices in all three lists simultaneously. */
	userfs_queue_init(&queue);
	check_int(userfs_queue_put_request(&queue, &req_deliv, 1U), 0, "put req_deliv");
	check_int(userfs_queue_put_request(&queue, &req_aband, 2U), 0, "put req_aband");
	check_int(userfs_queue_put_request(&queue, &req_copy, 3U), 0, "put req_copy");
	userfs_queue_put_notice(&queue, &notice_copy, 4U);
	userfs_queue_put_notice(&queue, &notice_wait, 5U);
	check_int(userfs_queue_put_request(&queue, &req_wait, 6U), 0, "put req_wait");

	/* Delivers req_deliv and req_aband (then abandons req_aband). */
	check_ptr(userfs_queue_take(&queue), &req_deliv, "take req_deliv");
	check_int(userfs_queue_finish_take(&queue, &req_deliv), 0, "finish_take req_deliv");
	check_ptr(userfs_queue_take(&queue), &req_aband, "take req_aband");
	check_int(userfs_queue_finish_take(&queue, &req_aband), 0, "finish_take req_aband");
	check_int(userfs_queue_abandon(&queue, &req_aband), 0, "abandon req_aband");

	/* Leaves req_copy and notice_copy in copying; notice_wait and req_wait stay in waiting. */
	check_ptr(userfs_queue_take(&queue), &req_copy, "take req_copy");
	check_ptr(userfs_queue_take(&queue), &notice_copy, "take notice_copy");
	check_uint(queue.outstanding, 4U, "4 outstanding requests before drain_requests");

	/* drain_requests pops req_wait, req_deliv, req_aband and leaves both notices intact. */
	ev = userfs_queue_drain_requests(&queue);
	check_ptr(ev, &req_wait, "drain_requests pops req_wait");
	check_int((int)req_wait.state, (int)USERFS_EVENT_DONE, "req_wait DONE");
	check_int(req_wait.error, EIO, "req_wait EIO");

	ev = userfs_queue_drain_requests(&queue);
	check_ptr(ev, &req_deliv, "drain_requests pops req_deliv");
	check_int((int)req_deliv.state, (int)USERFS_EVENT_DONE, "req_deliv DONE");
	check_int(req_deliv.error, EIO, "req_deliv EIO");

	ev = userfs_queue_drain_requests(&queue);
	check_ptr(ev, &req_aband, "drain_requests pops req_aband");
	check_int((int)req_aband.state, (int)USERFS_EVENT_ABANDONED, "req_aband stays ABANDONED");

	check_ptr(userfs_queue_drain_requests(&queue), NULL, "drain_requests stops once no requests remain");
	check_uint(queue.outstanding, 1U, "only req_copy remains outstanding");
	check_uint(req_copy.copy_drained, 1U, "req_copy marked copy_drained");
	check_uint(notice_copy.copy_drained, 0U, "notice_copy NOT marked copy_drained");
	check_int(userfs_queue_has_waiting(&queue), 1, "notice_wait still in waiting");

	/* Untaking notice_copy puts it back at the head of waiting ahead of notice_wait. */
	rc = userfs_queue_untake(&queue, &notice_copy);
	check_int(rc, 0, "untake notice_copy succeeds after drain_requests");
	check_ptr(userfs_queue_take(&queue), &notice_copy, "notice_copy back at head");

	/* Finishing req_copy retires it with DONE/EIO and returns 1. */
	rc = userfs_queue_finish_take(&queue, &req_copy);
	check_int(rc, 1, "finish_take drained req_copy returns 1");
	check_int((int)req_copy.state, (int)USERFS_EVENT_DONE, "req_copy DONE");
	check_int(req_copy.error, EIO, "req_copy EIO");
	check_uint(queue.outstanding, 0U, "outstanding == 0");

	/* Full drain now marks notice_copy in copying and pops notice_wait from waiting. */
	ev = userfs_queue_drain(&queue);
	check_ptr(ev, &notice_wait, "drain pops notice_wait");
	check_int((int)notice_wait.state, (int)USERFS_EVENT_IDLE, "drain notice_wait -> IDLE");
	check_ptr(userfs_queue_drain(&queue), NULL, "drain returns NULL when waiting/taken empty");
	check_uint(notice_copy.copy_drained, 1U, "drain marks notice_copy");
	rc = userfs_queue_untake(&queue, &notice_copy);
	check_int(rc, 2, "untake drained notice_copy returns 2");
	check_int((int)notice_copy.state, (int)USERFS_EVENT_IDLE, "drained notice_copy -> IDLE");
	check_int(userfs_queue_has_waiting(&queue), 0, "waiting empty after full drain");
}

/* Exercises drain_requests and oldest behind 4096 notices while preserving overall FIFO. */
static void
test_many_notices_drain_and_oldest(void)
{
	struct userfs_queue queue;
	struct userfs_event *notices;
	struct userfs_event reqs[USERFS_QUEUE_MAX_OUTSTANDING];
	struct userfs_event *ev;
	unsigned index;
	const unsigned notice_count = 4096U;

	/* Allocates 4096 notices on the heap to avoid large stack frames. */
	notices = (struct userfs_event *)calloc(notice_count, sizeof(*notices));
	if (notices == NULL) {
		printf("FAIL: out of memory in test_many_notices_drain_and_oldest\n");
		exit(1);
	}

	/* Enqueues 4096 notices followed by 256 requests and verifies oldest and drain_requests. */
	userfs_queue_init(&queue);
	for (index = 0U; index < notice_count; index++)
		userfs_queue_put_notice(&queue, &notices[index], (uint64_t)index + 1U);

	check_u64(userfs_queue_oldest(&queue), UINT64_MAX, "4096 notices oldest UINT64_MAX");
	for (index = 0U; index < USERFS_QUEUE_MAX_OUTSTANDING; index++) {
		check_int(userfs_queue_put_request(&queue, &reqs[index], (uint64_t)10000U + index),
			  0,
			  "put req behind 4096 notices");
		check_u64(userfs_queue_oldest(&queue), 10000U, "oldest behind 4096 notices is first req");
	}

	/* Drains all 256 requests in exact order while keeping all 4096 notices intact. */
	for (index = 0U; index < USERFS_QUEUE_MAX_OUTSTANDING; index++) {
		ev = userfs_queue_drain_requests(&queue);
		check_ptr(ev, &reqs[index], "drain_requests pops req in order behind 4096 notices");
		if (ev != NULL) {
			check_int((int)ev->state, (int)USERFS_EVENT_DONE, "drained req DONE");
			check_int(ev->error, EIO, "drained req EIO");
		}
	}

	check_ptr(userfs_queue_drain_requests(&queue), NULL, "drain_requests NULL once reqs drained");
	check_uint(queue.outstanding, 0U, "outstanding 0 after drain_requests");
	check_u64(userfs_queue_oldest(&queue), UINT64_MAX, "oldest UINT64_MAX after drain_requests");
	check_int(userfs_queue_has_waiting(&queue), 1, "4096 notices still waiting");

	/* Takes all 4096 notices in exact FIFO order. */
	for (index = 0U; index < notice_count; index++) {
		ev = userfs_queue_take(&queue);
		check_ptr(ev, &notices[index], "notice FIFO preserved after drain_requests");
		check_int(userfs_queue_finish_take(&queue, ev), 0, "finish_take preserved notice");
	}

	check_int(userfs_queue_has_waiting(&queue), 0, "all 4096 notices drained via take");

	/* Interleaves notices and requests and verifies combined FIFO on take. */
	userfs_queue_init(&queue);
	for (index = 0U; index < 32U; index++) {
		userfs_queue_put_notice(&queue, &notices[index], (uint64_t)(index * 2U) + 1U);
		check_int(userfs_queue_put_request(&queue, &reqs[index], (uint64_t)(index * 2U) + 2U),
			  0,
			  "interleaved put req");
	}

	check_u64(userfs_queue_oldest(&queue), 2U, "interleaved oldest is req 0");
	for (index = 0U; index < 32U; index++) {
		ev = userfs_queue_take(&queue);
		check_ptr(ev, &notices[index], "interleaved FIFO notice");
		check_int(userfs_queue_finish_take(&queue, ev), 0, "interleaved finish_take notice");
		check_u64(userfs_queue_oldest(&queue), (uint64_t)(index * 2U) + 2U, "interleaved oldest tracks next req");
		ev = userfs_queue_take(&queue);
		check_ptr(ev, &reqs[index], "interleaved FIFO request");
		check_int(userfs_queue_finish_take(&queue, ev), 0, "interleaved finish_take req");
		check_int(userfs_queue_finish(&queue, ev, 0), 0, "interleaved finish req");
	}

	check_u64(userfs_queue_oldest(&queue), UINT64_MAX, "interleaved oldest empty at end");
	free(notices);
}

/* Verifies the 256-request cap, EAGAIN on 257th, ABANDONED counting and notice exemption. */
static void
test_outstanding_cap_and_abandoned(void)
{
	struct userfs_queue queue;
	struct userfs_event reqs[USERFS_QUEUE_MAX_OUTSTANDING];
	struct userfs_event extra;
	struct userfs_event notice;
	struct userfs_event *ev;
	unsigned index;
	int rc;

	/* Fills the queue to 256 requests and verifies the 257th returns EAGAIN. */
	userfs_queue_init(&queue);
	for (index = 0U; index < USERFS_QUEUE_MAX_OUTSTANDING; index++) {
		rc = userfs_queue_put_request(&queue, &reqs[index], (uint64_t)index + 1U);
		check_int(rc, 0, "fill 256 requests");
	}

	check_uint(queue.outstanding, USERFS_QUEUE_MAX_OUTSTANDING, "outstanding == 256");
	rc = userfs_queue_put_request(&queue, &extra, 999U);
	check_int(rc, EAGAIN, "257th request returns EAGAIN");

	/* Notices must still enqueue even when 256 requests are outstanding. */
	userfs_queue_put_notice(&queue, &notice, 1000U);
	check_uint(queue.outstanding, USERFS_QUEUE_MAX_OUTSTANDING, "notice does not raise outstanding");

	/* Delivers and abandons all 256 requests: ABANDONED must still count toward the 256 cap. */
	for (index = 0U; index < USERFS_QUEUE_MAX_OUTSTANDING; index++) {
		ev = userfs_queue_take(&queue);
		check_ptr(ev, &reqs[index], "take filled request");
		check_int(userfs_queue_finish_take(&queue, ev), 0, "deliver filled request");
		check_int(userfs_queue_abandon(&queue, ev), 0, "abandon delivered request");
	}

	check_uint(queue.outstanding, USERFS_QUEUE_MAX_OUTSTANDING, "256 ABANDONED still counted");
	rc = userfs_queue_put_request(&queue, &extra, 1001U);
	check_int(rc, EAGAIN, "257th blocked by 256 ABANDONED");

	/* Finishing one ABANDONED request frees exactly one slot. */
	check_int(userfs_queue_finish(&queue, &reqs[0], 0), 1, "finish one ABANDONED");
	check_uint(queue.outstanding, USERFS_QUEUE_MAX_OUTSTANDING - 1U, "outstanding drops to 255");
	rc = userfs_queue_put_request(&queue, &extra, 1002U);
	check_int(rc, 0, "new request succeeds once slot opens");

	/* Full drain clears all remaining 256 requests and the 1 notice. */
	index = 0U;
	for (;;) {
		ev = userfs_queue_drain(&queue);
		if (ev == NULL)
			break;

		index++;
	}

	check_uint(index, USERFS_QUEUE_MAX_OUTSTANDING + 1U, "drain returns all 256 reqs + 1 notice");
	check_uint(queue.outstanding, 0U, "outstanding == 0 after drain");
}

/* Exercises detached-event misuse guards and userfs_queue_has_notices(). */
static void
test_detached_guards_and_has_notices(void)
{
	struct userfs_queue queue;
	struct userfs_event req1;
	struct userfs_event req2;
	struct userfs_event req3;
	struct userfs_event synthetic;
	struct userfs_event notice1;
	struct userfs_event notice2;
	struct userfs_event *ev;
	int rc;

	/* Sets up an abandoned request and tests double finish (next == NULL) returns -1. */
	userfs_queue_init(&queue);
	check_int(userfs_queue_put_request(&queue, &req1, 10U), 0, "detached put req1");
	check_int(userfs_queue_put_request(&queue, &req2, 20U), 0, "detached put req2");
	check_ptr(userfs_queue_take(&queue), &req1, "detached take req1");
	check_int(userfs_queue_finish_take(&queue, &req1), 0, "detached finish_take req1");
	check_int(userfs_queue_abandon(&queue, &req1), 0, "detached abandon req1");
	check_int(userfs_queue_finish(&queue, &req1, 0), 1, "first finish ABANDONED returns 1");
	check_ptr(req1.next, NULL, "finished ABANDONED next is NULL");
	check_uint(queue.outstanding, 1U, "outstanding is 1 (req2)");

	/* Second finish on the already-detached ABANDONED event must return -1 without crashing. */
	rc = userfs_queue_finish(&queue, &req1, 0);
	check_int(rc, -1, "second finish on detached ABANDONED returns -1");
	check_uint(queue.outstanding, 1U, "outstanding stays 1 after rejected finish");

	/* Drained ABANDONED request (state still ABANDONED, next == NULL) also refuses finish. */
	check_ptr(userfs_queue_take(&queue), &req2, "detached take req2");
	check_int(userfs_queue_finish_take(&queue, &req2), 0, "detached finish_take req2");
	check_int(userfs_queue_abandon(&queue, &req2), 0, "detached abandon req2");
	ev = userfs_queue_drain_requests(&queue);
	check_ptr(ev, &req2, "drain_requests returns ABANDONED req2");
	check_int((int)req2.state, (int)USERFS_EVENT_ABANDONED, "drained req2 still ABANDONED");
	check_int(userfs_queue_finish(&queue, &req2, 0), -1, "finish after drain_requests returns -1");
	check_uint(queue.outstanding, 0U, "outstanding stays 0");

	/* finish_take returning 2 (drained+abandoned, state ABANDONED, next == NULL) refuses finish. */
	check_int(userfs_queue_put_request(&queue, &req3, 30U), 0, "detached put req3");
	check_ptr(userfs_queue_take(&queue), &req3, "detached take req3");
	check_int(userfs_queue_abandon(&queue, &req3), 0, "abandon copying req3");
	check_ptr(userfs_queue_drain(&queue), NULL, "drain marks copying req3");
	check_int(userfs_queue_finish_take(&queue, &req3), 2, "finish_take drained+abandoned returns 2");
	check_int((int)req3.state, (int)USERFS_EVENT_ABANDONED, "req3 state ABANDONED");
	check_int(userfs_queue_finish(&queue, &req3, 0), -1, "finish after finish_take(2) returns -1");
	check_uint(queue.outstanding, 0U, "outstanding stays 0 after req3");

	/* Detached synthetic events in DELIVERED, COPYING or QUEUED also return -1. */
	memset(&synthetic, 0, sizeof(synthetic));
	synthetic.id = 99U;
	synthetic.state = USERFS_EVENT_DELIVERED;
	check_int(userfs_queue_finish(&queue, &synthetic, 0), -1, "finish detached DELIVERED returns -1");
	check_int(userfs_queue_abandon(&queue, &synthetic), -1, "abandon detached DELIVERED returns -1");
	synthetic.state = USERFS_EVENT_COPYING;
	check_int(userfs_queue_finish_take(&queue, &synthetic), -1, "finish_take detached COPYING returns -1");
	check_int(userfs_queue_untake(&queue, &synthetic), -1, "untake detached COPYING returns -1");
	check_int(userfs_queue_abandon(&queue, &synthetic), -1, "abandon detached COPYING returns -1");
	synthetic.state = USERFS_EVENT_QUEUED;
	check_int(userfs_queue_abandon(&queue, &synthetic), -1, "abandon detached QUEUED returns -1");

	/* Exercises userfs_queue_has_notices() across waiting, copying, untake, drain_requests and drain. */
	userfs_queue_init(&queue);
	check_int(userfs_queue_has_notices(NULL), 0, "has_notices NULL");
	check_int(userfs_queue_has_notices(&queue), 0, "has_notices empty");

	/* Requests in waiting, copying and taken must not make has_notices return 1. */
	check_int(userfs_queue_put_request(&queue, &req1, 1U), 0, "has_notices put req1");
	check_int(userfs_queue_put_request(&queue, &req2, 2U), 0, "has_notices put req2");
	check_int(userfs_queue_put_request(&queue, &req3, 3U), 0, "has_notices put req3");
	check_ptr(userfs_queue_take(&queue), &req1, "has_notices take req1");
	check_int(userfs_queue_finish_take(&queue, &req1), 0, "has_notices deliver req1");
	check_ptr(userfs_queue_take(&queue), &req2, "has_notices take req2");
	check_int(userfs_queue_has_notices(&queue), 0, "has_notices 0 with requests in all lists");

	/* Enqueues two notices, then drains all requests as in normal unmount. */
	userfs_queue_put_notice(&queue, &notice1, 4U);
	userfs_queue_put_notice(&queue, &notice2, 5U);
	check_int(userfs_queue_has_notices(&queue), 1, "has_notices 1 with waiting notices");
	while (userfs_queue_drain_requests(&queue) != NULL)
		;
	check_int(userfs_queue_finish_take(&queue, &req2), 1, "has_notices finish_take drained req2");
	check_int(userfs_queue_has_notices(&queue), 1, "has_notices 1 after drain_requests");

	/* Takes notice1 and finishes it; notice2 remains in waiting. */
	check_ptr(userfs_queue_take(&queue), &notice1, "has_notices take notice1");
	check_int(userfs_queue_has_waiting(&queue), 1, "notice2 still waiting");
	check_int(userfs_queue_has_notices(&queue), 1, "has_notices 1 with notice1 copying and notice2 waiting");
	check_int(userfs_queue_finish_take(&queue, &notice1), 0, "has_notices finish_take notice1");
	check_int(userfs_queue_has_notices(&queue), 1, "has_notices 1 with notice2 waiting");

	/* Takes last notice into copying: waiting is now empty, but has_notices MUST stay 1. */
	check_ptr(userfs_queue_take(&queue), &notice2, "has_notices take notice2");
	check_int(userfs_queue_has_waiting(&queue), 0, "waiting empty while notice2 copying");
	check_int(userfs_queue_has_notices(&queue), 1, "has_notices 1 while notice2 in copying");

	/* Untakes notice2 (EFAULT): returns to waiting and has_notices stays 1. */
	check_int(userfs_queue_untake(&queue, &notice2), 0, "has_notices untake notice2");
	check_int(userfs_queue_has_waiting(&queue), 1, "notice2 back in waiting");
	check_int(userfs_queue_has_notices(&queue), 1, "has_notices 1 after untake");

	/* Takes notice2 again and finishes copyout: now has_notices drops to 0. */
	check_ptr(userfs_queue_take(&queue), &notice2, "has_notices re-take notice2");
	check_int(userfs_queue_has_notices(&queue), 1, "has_notices 1 during re-copy");
	check_int(userfs_queue_finish_take(&queue, &notice2), 0, "has_notices finish_take notice2");
	check_int(userfs_queue_has_notices(&queue), 0, "has_notices 0 once last notice finishes");

	/* Tests drain while a notice is in copying: stays 1 until untake(2) retires it. */
	userfs_queue_put_notice(&queue, &notice1, 6U);
	check_ptr(userfs_queue_take(&queue), &notice1, "has_notices take notice1 for drain");
	check_ptr(userfs_queue_drain(&queue), NULL, "drain marks copying notice1");
	check_int(userfs_queue_has_notices(&queue), 1, "has_notices 1 until copying notice1 retires");
	check_int(userfs_queue_untake(&queue, &notice1), 2, "untake drained notice1 returns 2");
	check_int(userfs_queue_has_notices(&queue), 0, "has_notices 0 after drained notice1 retires");
}

/* Exercises 64-bit id wrap-around skipping 0 and defensive NULL-pointer checks. */
static void
test_id_wrap_and_null_guards(void)
{
	struct userfs_queue queue;
	struct userfs_event req1;
	struct userfs_event req2;

	/* Verifies next_id wraps from UINT64_MAX directly to 1, never yielding 0. */
	userfs_queue_init(&queue);
	queue.next_id = UINT64_MAX;
	check_int(userfs_queue_put_request(&queue, &req1, 1U), 0, "put at UINT64_MAX");
	check_u64(req1.id, UINT64_MAX, "req1 id == UINT64_MAX");
	check_int(userfs_queue_put_request(&queue, &req2, 2U), 0, "put after wrap");
	check_u64(req2.id, 1U, "req2 id wrapped to 1, skipping 0");

	/* Verifies defensive NULL guards never crash. */
	check_int(userfs_queue_put_request(NULL, &req1, 0U), EINVAL, "put_request NULL queue");
	check_int(userfs_queue_put_request(&queue, NULL, 0U), EINVAL, "put_request NULL event");
	check_ptr(userfs_queue_take(NULL), NULL, "take NULL");
	check_ptr(userfs_queue_find(NULL, 1U), NULL, "find NULL queue");
	check_ptr(userfs_queue_find(&queue, 0U), NULL, "find id 0");
	check_int(userfs_queue_finish_take(NULL, &req1), -1, "finish_take NULL");
	check_int(userfs_queue_untake(NULL, &req1), -1, "untake NULL");
	check_int(userfs_queue_finish(NULL, &req1, 0), -1, "finish NULL");
	check_int(userfs_queue_abandon(NULL, &req1), -1, "abandon NULL");
	check_ptr(userfs_queue_drain(NULL), NULL, "drain NULL");
	check_ptr(userfs_queue_drain_requests(NULL), NULL, "drain_requests NULL");
	check_u64(userfs_queue_oldest(NULL), UINT64_MAX, "oldest NULL");
	check_int(userfs_queue_has_waiting(NULL), 0, "has_waiting NULL");
}

/* Launches the exhaustive depth-8 exploration of 3 requests and 1 notice. */
static void
test_exhaustive_depth8(void)
{
	struct sim_snapshot initial;
	unsigned index;

	/* Builds the clean initial snapshot for 3 requests and 1 notice. */
	memset(&initial, 0, sizeof(initial));
	initial.next_id = 1U;
	for (index = 0U; index < DFS_EVENT_COUNT; index++) {
		initial.meta[index].loc = SIM_LOC_UNUSED;
		initial.meta[index].state = USERFS_EVENT_IDLE;
		if (index == DFS_NOTICE_INDEX)
			initial.meta[index].is_notice = 1U;
	}

	/* Restores and verifies the initial empty state, then explores all sequences up to depth 8. */
	restore_snapshot(&initial);
	verify_dfs_invariants(&initial);
	dfs_explore(&initial, 0U);
}
