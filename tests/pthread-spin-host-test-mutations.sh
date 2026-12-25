#!/bin/sh
# Runs mutation tests against tests/pthread-spin-host-test.sh.
# Each mutant introduces one deliberate defect into a copy of src/libc/pthread.c;
# the host test must FAIL on every mutant and PASS on the clean source.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/src/libc/pthread.c"
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/pthread-spin-mutations.XXXXXX")

# Verifies clean source passes first.
out=$(sh "$ROOT/tests/pthread-spin-host-test.sh" "$SRC" "$WORK/clean" 2>&1) || {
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
	if out=$(sh "$ROOT/tests/pthread-spin-host-test.sh" "$WORK/$id/pthread.c" "$WORK/$id/build" 2>&1); then
		echo "$id ($desc): SURVIVED"
		echo "$out"
		failed=$((failed + 1))
	else
		first_fail=$(printf '%s\n' "$out" | grep -m1 'FAIL' || printf '%s\n' "$out" | tail -n 1)
		echo "$id ($desc): KILLED ($first_fail)"
	fi
}

# M1: Always wakes with the private key instead of pshared.
run_mutant "M1" "wake always private" \
	's/usync_wake_word_flags\(lock, 1, pshared\);/(void)pshared; usync_wake_word_flags(lock, 1, 0);/'

# M2: trylock clears bit 31 by exchanging with SPIN_LOCKED.
run_mutant "M2" "trylock clears shared bit" \
	's/__atomic_fetch_or\(lock, SPIN_LOCKED, __ATOMIC_ACQUIRE\)/__atomic_exchange_n(lock, SPIN_LOCKED, __ATOMIC_ACQUIRE)/'

# M3: unlock reads the shared bit after releasing bit 0.
run_mutant "M3" "unlock reads lock word after release" \
	's/\(void\)__atomic_fetch_and\(lock, ~SPIN_LOCKED, __ATOMIC_RELEASE\);\n\tusync_wake_word_flags\(lock, 1, pshared\);/(void)__atomic_fetch_and(lock, ~SPIN_LOCKED, __ATOMIC_RELEASE);\n\tword = __atomic_load_n(lock, __ATOMIC_RELAXED);\n\tpshared = (word & SPIN_SHARED) != 0 ? 1 : 0;\n\tusync_wake_word_flags(lock, 1, pshared);/'

# M4: lock waits on SPIN_LOCKED (1) instead of the loaded word value.
run_mutant "M4" "lock waits on literal 1 instead of loaded word" \
	's/usync_wait_word_flags\(lock, word, NULL, pshared\)/usync_wait_word_flags(lock, SPIN_LOCKED, NULL, pshared)/'

if [ "$failed" -ne 0 ]; then
	echo "pthread-spin-host-test-mutations: FAIL ($failed)"
	exit 1
fi

echo "pthread-spin-host-test-mutations: PASS"
