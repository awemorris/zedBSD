#!/bin/sh
# Runs mutation tests against tests/fork-heap-env-host-test.sh.
# Each mutant introduces one deliberate defect into a copy of src/libc/pthread.c;
# the host test must FAIL on every mutant and PASS on the clean source.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/src/libc/pthread.c"
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/fork-heap-env-mutations.XXXXXX")

# Verifies clean source passes first (fast stress for quick feedback).
out=$(sh "$ROOT/tests/fork-heap-env-host-test.sh" "$SRC" "$WORK/clean" --fast 2>&1) || {
	echo "CLEAN FAILED:"
	echo "$out"
	exit 1
}
echo "CLEAN: PASS"

failed=0

run_mutant() {
	id="$1"
	desc="$2"
	expr="$3"
	mkdir -p "$WORK/$id"
	perl -0pe "$expr" "$SRC" > "$WORK/$id/pthread.c"
	if cmp -s "$SRC" "$WORK/$id/pthread.c"; then
		echo "$id ($desc): MUTATION DID NOT APPLY"
		failed=$((failed + 1))
		return
	fi
	if out=$(sh "$ROOT/tests/fork-heap-env-host-test.sh" "$WORK/$id/pthread.c" "$WORK/$id/build" --fast 2>&1); then
		echo "$id ($desc): SURVIVED"
		echo "$out"
		failed=$((failed + 1))
	else
		first_fail=$(printf '%s\n' "$out" | grep -m1 'FAIL' || printf '%s\n' "$out" | tail -n 1)
		echo "$id ($desc): KILLED ($first_fail)"
	fi
}

# M1: Do not acquire heap_lock in __pthread_fork_prepare.
run_mutant "M1" "prepare skips heap_lock" \
	's/(word_lock\(&environment_lock\);\n)\t\tword_lock\(&heap_lock\);\n/$1/'

# M2: Reverse lock order in prepare (heap_lock before environment_lock).
run_mutant "M2" "prepare reverses heap and environment lock order" \
	's/word_lock\(&environment_lock\);\n\t\tword_lock\(&heap_lock\);/word_lock(&heap_lock);\n\t\tword_lock(&environment_lock);/'

# M3: Parent forgets to unlock heap_lock.
run_mutant "M3" "parent forgets to release heap_lock" \
	's/word_unlock\(&heap_lock\);\n(\t\tword_unlock\(&environment_lock\);)/$1/'

# M4: A process without threads takes the locks too.
run_mutant "M4" "prepare takes the locks without threads" \
	's/atfork_heap_held = __atomic_load_n\(&threads_created, __ATOMIC_ACQUIRE\);/atfork_heap_held = __atomic_load_n(&threads_created, __ATOMIC_ACQUIRE) | 1U;/'

# M5: The parent gives back locks that prepare did not take.
run_mutant "M5" "parent always releases" \
	's/if \(atfork_heap_held != 0\) \{\n\t\tword_unlock/if (atfork_heap_held != 0 || 1) {\n\t\tword_unlock/'

# M6, M7: The child leaves a lock held.
run_mutant "M6" "child keeps heap_lock" 's/\n\theap_lock = 0;//'
run_mutant "M7" "child keeps environment_lock" 's/\n\tenvironment_lock = 0;//'

# M8: The child frees the heap lock only after the loader hook.
run_mutant "M8" "child frees heap_lock after the loader hook" \
	's/\n\theap_lock = 0;(.*?RTLD_CALL\(fork_child\)\(\);)/$1\n\theap_lock = 0;/s'

if [ "$failed" -ne 0 ]; then
	echo "fork-heap-env-host-test-mutations: FAIL ($failed)"
	exit 1
fi

echo "fork-heap-env-host-test-mutations: PASS"
