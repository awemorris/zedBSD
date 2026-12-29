#!/bin/sh
# Mutation check for userfs-queue and userfs-present host test suites.
#
#   sh tests/userfs-queue-host-test-mutations.sh
#
# Each mutation introduces one defect into a copy of src/kern/fs/userfs-queue.c
# or src/kern/fs/userfs-present.c under build/tmp and requires the matching
# host test suite to FAIL.  Any mutation whose target text is not found, that
# fails to build, or that survives fails the run.  Nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1

QUEUE_SRC=$ROOT/src/kern/fs/userfs-queue.c
PRESENT_SRC=$ROOT/src/kern/fs/userfs-present.c
QUEUE_TEST=$ROOT/tests/userfs-queue-host-test.c
PRESENT_TEST=$ROOT/tests/userfs-present-host-test.c

mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-queue-mut.XXXXXX")
echo "work directory: $WORK"

if [ ! -f "$QUEUE_SRC" ] || [ ! -f "$PRESENT_SRC" ] || \
   [ ! -f "$QUEUE_TEST" ] || [ ! -f "$PRESENT_TEST" ]; then
	echo "FAIL: missing source or test file"
	echo "checks: 0"
	echo "userfs-queue-host-test-mutations.sh: FAIL"
	exit 1
fi

CC=
for candidate in clang gcc; do
	if command -v "$candidate" >/dev/null 2>&1; then
		CC=$candidate
		break
	fi
done

if [ -z "$CC" ]; then
	echo "FAIL: no C compiler found"
	echo "checks: 0"
	echo "userfs-queue-host-test-mutations.sh: FAIL"
	exit 1
fi

build_and_run() {
	test_file=$1
	src_file=$2
	out_dir=$3
	if ! "$CC" -m64 -std=c11 -pedantic -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$ROOT/include" -I"$ROOT/src" \
	    "$test_file" "$src_file" \
	    -o "$out_dir/test" >"$out_dir/build.log" 2>&1; then
		return 2
	fi
	if timeout 120 "$out_dir/test" >"$out_dir/run.log" 2>&1 </dev/null; then
		return 0
	fi
	return 1
}

mkdir -p "$WORK/base-queue" "$WORK/base-present"
build_and_run "$QUEUE_TEST" "$QUEUE_SRC" "$WORK/base-queue"
base_q_rc=$?
if [ "$base_q_rc" -ne 0 ]; then
	echo "FAIL: unmutated queue test failed (rc=$base_q_rc)"
	echo "checks: 0"
	echo "userfs-queue-host-test-mutations.sh: FAIL"
	exit 1
fi

build_and_run "$PRESENT_TEST" "$PRESENT_SRC" "$WORK/base-present"
base_p_rc=$?
if [ "$base_p_rc" -ne 0 ]; then
	echo "FAIL: unmutated present test failed (rc=$base_p_rc)"
	echo "checks: 0"
	echo "userfs-queue-host-test-mutations.sh: FAIL"
	exit 1
fi

survived=0
total=0

# mutate ID TARGET OLD NEW: TARGET is "queue" or "present".
mutate() {
	id=$1
	target=$2
	old_text=$3
	new_text=$4
	total=$((total + 1))
	mkdir -p "$WORK/$id"

	if [ "$target" = "queue" ]; then
		src_in=$QUEUE_SRC
		src_out=$WORK/$id/userfs-queue.c
		test_in=$QUEUE_TEST
	else
		src_in=$PRESENT_SRC
		src_out=$WORK/$id/userfs-present.c
		test_in=$PRESENT_TEST
	fi

	if ! SRC=$src_in OUT=$src_out OLD=$old_text NEW=$new_text /usr/bin/python3 -I -c '
import os
src = open(os.environ["SRC"]).read()
old = os.environ["OLD"]
if old not in src:
    raise SystemExit(1)
out = src.replace(old, os.environ["NEW"], 1)
if out == src:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(out)
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi

	build_and_run "$test_in" "$src_out" "$WORK/$id"
	rc=$?
	if [ "$rc" -eq 2 ]; then
		echo "$id: DID NOT BUILD (see $WORK/$id/build.log)"
		survived=$((survived + 1))
	elif [ "$rc" -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: stop counting ABANDONED requests in outstanding.
mutate M1 queue \
	"	/* Keeps a delivered request's header in taken and counted until REPLY or drain. */
	event->state = USERFS_EVENT_ABANDONED;" \
	"	/* Keeps a delivered request's header in taken and counted until REPLY or drain. */
	event->state = USERFS_EVENT_ABANDONED;
	queue->outstanding--;"

# M2: push taken event directly into taken during userfs_queue_take() so find() sees COPYING.
mutate M2 queue \
	"	event->state = USERFS_EVENT_COPYING;
	event->copy_abandoned = 0U;
	event->copy_drained = 0U;
	userfs_list_push_tail(&queue->copying, event);" \
	"	event->state = USERFS_EVENT_COPYING;
	event->copy_abandoned = 0U;
	event->copy_drained = 0U;
	userfs_list_push_tail(&queue->taken, event);"

# M3: unlink a COPYING request immediately inside userfs_queue_abandon().
mutate M3 queue \
	"	if (event->state == USERFS_EVENT_COPYING) {
		event->copy_abandoned = 1U;

		return 0;
	}" \
	"	if (event->state == USERFS_EVENT_COPYING) {
		userfs_list_remove(event);
		if (event->id != 0U)
			queue->outstanding--;

		event->state = USERFS_EVENT_IDLE;

		return 1;
	}"

# M4: push an untaken request to the tail of waiting instead of put order.
mutate M4 queue \
	"	/* Restores a live request to its original put-order position with its queued time intact. */
	event->state = USERFS_EVENT_QUEUED;
	userfs_list_insert_ordered(&queue->waiting, event);
	userfs_req_list_insert_ordered(&queue->waiting_req_head,
				       &queue->waiting_req_tail,
				       event);" \
	"	/* Restores a live request to its original put-order position with its queued time intact. */
	(void)userfs_req_list_insert_ordered;
	event->state = USERFS_EVENT_QUEUED;
	userfs_list_push_tail(&queue->waiting, event);
	userfs_req_list_push_tail(&queue->waiting_req_head,
				  &queue->waiting_req_tail,
				  event);"

# M5: push an untaken notice to the tail of waiting instead of put order.
mutate M5 queue \
	"		/* Restores an undrained notice to its original put-order position in waiting. */
		event->state = USERFS_EVENT_QUEUED;
		event->copy_abandoned = 0U;
		event->copy_drained = 0U;
		userfs_list_insert_ordered(&queue->waiting, event);" \
	"		/* Restores an undrained notice to its original put-order position in waiting. */
		event->state = USERFS_EVENT_QUEUED;
		event->copy_abandoned = 0U;
		event->copy_drained = 0U;
		userfs_list_push_tail(&queue->waiting, event);"

# M6: unlink a DELIVERED request in userfs_queue_abandon() instead of marking it ABANDONED.
mutate M6 queue \
	"	/* Keeps a delivered request's header in taken and counted until REPLY or drain. */
	event->state = USERFS_EVENT_ABANDONED;

	/* Succeeded: the delivered request is marked abandoned without freeing it yet. */
	return 0;" \
	"	/* Keeps a delivered request's header in taken and counted until REPLY or drain. */
	userfs_list_remove(event);
	queue->outstanding--;
	event->state = USERFS_EVENT_IDLE;

	/* Succeeded: the delivered request is marked abandoned without freeing it yet. */
	return 1;"

# M7: silently drop waiting notices inside userfs_queue_drain() instead of returning them.
mutate M7 queue \
	"	/* Pops the next waiting event (request or notice) first. */
	if (queue->waiting.next != &queue->waiting) {
		event = queue->waiting.next;
		userfs_list_remove(event);

		/* Retires notices to IDLE and queued requests to DONE with EIO. */
		if (event->id == 0U) {
			queue->waiting_notices--;
			event->state = USERFS_EVENT_IDLE;
		} else {
			userfs_req_list_remove(&queue->waiting_req_head,
					       &queue->waiting_req_tail,
					       event);
			queue->outstanding--;
			event->state = USERFS_EVENT_DONE;
			event->error = EIO;
		}

		return event;
	}" \
	"	/* Pops the next waiting event (request or notice) first. */
	while (queue->waiting.next != &queue->waiting) {
		event = queue->waiting.next;
		userfs_list_remove(event);

		/* Retires notices to IDLE and queued requests to DONE with EIO. */
		if (event->id == 0U) {
			queue->waiting_notices--;
			event->state = USERFS_EVENT_IDLE;
			continue;
		}

		userfs_req_list_remove(&queue->waiting_req_head,
				       &queue->waiting_req_tail,
				       event);
		queue->outstanding--;
		event->state = USERFS_EVENT_DONE;
		event->error = EIO;

		return event;
	}"

# M8: make userfs_queue_drain_requests() pop waiting notices as well as requests.
mutate M8 queue \
	"	/* Pops the first waiting request in O(1) while leaving queued notices in place. */
	if (queue->waiting_req_head != NULL) {
		event = queue->waiting_req_head;
		userfs_list_remove(event);
		userfs_req_list_remove(&queue->waiting_req_head,
				       &queue->waiting_req_tail,
				       event);
		queue->outstanding--;
		event->state = USERFS_EVENT_DONE;
		event->error = EIO;

		return event;
	}" \
	"	/* Pops the first waiting request in O(1) while leaving queued notices in place. */
	if (queue->waiting.next != &queue->waiting) {
		event = queue->waiting.next;
		userfs_list_remove(event);
		if (event->id == 0U) {
			queue->waiting_notices--;
			event->state = USERFS_EVENT_IDLE;
		} else {
			userfs_req_list_remove(&queue->waiting_req_head,
					       &queue->waiting_req_tail,
					       event);
			queue->outstanding--;
			event->state = USERFS_EVENT_DONE;
			event->error = EIO;
		}

		return event;
	}"

# M9: make userfs_queue_drain_requests() mark copying notices copy_drained as well.
mutate M9 queue \
	"	/* Marks only requests in RECEIVE copyout, leaving in-flight notices undisturbed. */
	for (event = queue->copying_req_head; event != NULL; event = event->req_next)
		event->copy_drained = 1U;" \
	"	/* Marks only requests in RECEIVE copyout, leaving in-flight notices undisturbed. */
	for (event = queue->copying.next; event != &queue->copying; event = event->next)
		event->copy_drained = 1U;"

# M10: increment present->units in userfs_present_mark() even when the bit is already set.
mutate M10 present \
	"		/* Advances present->units only when the bit transitions from absent to present. */
		if ((chunk[word_index] & bit_mask) == 0U) {
			chunk[word_index] |= bit_mask;
			present->units++;
		}" \
	"		/* Advances present->units only when the bit transitions from absent to present. */
		chunk[word_index] |= bit_mask;
		present->units++;"

# M11: always add 32 in userfs_present_mark()'s aligned word path regardless of existing bits.
mutate M11 present \
	"		/* Handles a full aligned 32-unit word in one step when already full or empty. */
		if (bit_index == 0U &&
		    last_unit - unit >= USERFS_PRESENT_WORD_BITS - 1U) {
			/* Skips words whose 32 units are already marked present. */
			if (chunk[word_index] == USERFS_PRESENT_WORD_ALL) {
				unit += USERFS_PRESENT_WORD_BITS;
				continue;
			}

			/* Fills completely absent words in one step and credits all 32 units. */
			if (chunk[word_index] == 0U) {
				chunk[word_index] = USERFS_PRESENT_WORD_ALL;
				present->units += USERFS_PRESENT_WORD_BITS;
				unit += USERFS_PRESENT_WORD_BITS;
				continue;
			}
		}" \
	"		/* Handles a full aligned 32-unit word in one step when already full or empty. */
		if (bit_index == 0U &&
		    last_unit - unit >= USERFS_PRESENT_WORD_BITS - 1U) {
			chunk[word_index] = USERFS_PRESENT_WORD_ALL;
			present->units += USERFS_PRESENT_WORD_BITS;
			unit += USERFS_PRESENT_WORD_BITS;
			continue;
		}"

# M12: add 32 in userfs_present_mark()'s aligned word path even for partially set words.
mutate M12 present \
	"			/* Fills completely absent words in one step and credits all 32 units. */
			if (chunk[word_index] == 0U) {
				chunk[word_index] = USERFS_PRESENT_WORD_ALL;
				present->units += USERFS_PRESENT_WORD_BITS;
				unit += USERFS_PRESENT_WORD_BITS;
				continue;
			}" \
	"			/* Fills completely absent words in one step and credits all 32 units. */
			chunk[word_index] = USERFS_PRESENT_WORD_ALL;
			present->units += USERFS_PRESENT_WORD_BITS;
			unit += USERFS_PRESENT_WORD_BITS;
			continue;"

# M13: push an untaken event blindly to the head of waiting instead of put order.
mutate M13 queue \
	"	/* Finds the first event queued after event, or head if event belongs at the tail. */
	for (cursor = head->next; cursor != head; cursor = cursor->next) {
		before = userfs_order_before(event->order, cursor->order);
		if (before != 0)
			break;
	}" \
	"	/* Finds the first event queued after event, or head if event belongs at the tail. */
	cursor = head->next;
	(void)before;"

# M14: compare sequence numbers with naive < instead of modular wrap-around subtraction.
mutate M14 queue \
	"	/* Unsigned modular subtraction places strictly later numbers in (0, 2^63). */
	diff = second - first;
	if (diff != 0U && diff < ((uint64_t)1U << 63))
		return 1;" \
	"	/* Unsigned modular subtraction places strictly later numbers in (0, 2^63). */
	(void)diff;
	if (first < second)
		return 1;"

# M15: omit detached-event guard (next == NULL) in userfs_queue_finish().
mutate M15 queue \
	"	/* Refuses finishing an event that has already been detached from taken. */
	if (event->next == NULL || event->previous == NULL)
		return -1;" \
	"	/* Refuses finishing an event that has already been detached from taken. */"

# M16: return 0 from userfs_present_next_absent() when maximum is smaller than one unit.
mutate M16 present \
	"		if (max_end_unit <= run_start) {
			cap_last_unit = run_start;
		} else {" \
	"		if (max_end_unit <= run_start) {
			return 0;
		} else {"

# M17: ignore copying notices inside userfs_queue_has_notices().
mutate M17 queue \
	"	/* Reports 1 when any notice is queued in waiting or currently in copying. */
	if (queue->waiting_notices != 0U || queue->copying_notices != 0U)
		return 1;" \
	"	/* Reports 1 when any notice is queued in waiting or currently in copying. */
	if (queue->waiting_notices != 0U)
		return 1;"

echo "checks: $total"
if [ "$total" -eq 0 ] || [ "$survived" -ne 0 ]; then
	echo "userfs-queue-host-test-mutations.sh: FAIL"
	exit 1
fi
echo "userfs-queue-host-test-mutations.sh: PASS"
