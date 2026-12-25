#!/bin/sh
# Runs mutation tests against tests/semaphore-host-test.sh.
# Each mutant introduces one deliberate defect into a copy of src/libc/semaphore.c;
# the host test must FAIL on every mutant and PASS on the clean source.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/src/libc/semaphore.c"
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/semaphore-mutations.XXXXXX")

# Verifies clean source passes first.
out=$(sh "$ROOT/tests/semaphore-host-test.sh" "$SRC" "$WORK/clean" 2>&1) || {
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
	perl -0pe "$expr" "$SRC" > "$WORK/$id/semaphore.c"
	if cmp -s "$SRC" "$WORK/$id/semaphore.c"; then
		echo "$id ($desc): MUTATION DID NOT APPLY"
		failed=$((failed + 1))
		return
	fi
	if out=$(sh "$ROOT/tests/semaphore-host-test.sh" "$WORK/$id/semaphore.c" "$WORK/$id/build" 2>&1); then
		echo "$id ($desc): SURVIVED"
		echo "$out"
		failed=$((failed + 1))
	else
		first_fail=$(printf '%s\n' "$out" | grep -m1 'FAIL' || printf '%s\n' "$out" | tail -n 1)
		echo "$id ($desc): KILLED ($first_fail)"
	fi
}

# M1: sem_post reads sem->value after CAS instead of inspecting the CAS old value.
run_mutant "M1" "sem_post reads new value after CAS" \
	's/if \(\(word & SEM_WAITERS_BIT\) != 0\)\n\t\tsem_usync_wake\(sem, pshared\);/if ((__atomic_load_n(\&sem->value, __ATOMIC_RELAXED) \& SEM_WAITERS_BIT) != 0)\n\t\tsem_usync_wake(sem, pshared);/'

# M2: sem_post clears SEM_WAITERS_BIT when incrementing count.
run_mutant "M2" "sem_post clears waiter bit" \
	's/next = \(word & SEM_WAITERS_BIT\) \| \(count \+ 1U\);/next = count + 1U;/'

# M3: sem_wait_common does not hand off wake on error/timeout/EINTR.
run_mutant "M3" "wait exit skips wake handoff" \
	's/if \(\(word & SEM_COUNT_MASK\) != 0\)\n\t\t\t\tsem_usync_wake\(sem, pshared\);/if (0 \&\& (word \& SEM_COUNT_MASK) != 0)\n\t\t\t\tsem_usync_wake(sem, pshared);/'

# M4: sem_getvalue does not mask out SEM_WAITERS_BIT.
run_mutant "M4" "sem_getvalue returns raw word with waiter bit" \
	's/\*result = \(int\)\(word & SEM_COUNT_MASK\);/*result = (int)word;/'

if [ "$failed" -ne 0 ]; then
	echo "semaphore-host-test-mutations: FAIL ($failed)"
	exit 1
fi

echo "semaphore-host-test-mutations: PASS"
