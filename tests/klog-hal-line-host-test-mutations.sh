#!/bin/sh
# Mutation check of tests/klog-hal-line-host-test.c.
#
#   sh tests/klog-hal-line-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/klog-hal-line.c; the
# test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last
# line with the count; exits 1 if any mutation survived or did not apply or
# did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/klog-hal-line-mut}
SRC=src/kern/klog-hal-line.c
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	rm -rf "${WORK:?}/$id"
	mkdir -p "$WORK/$id/src/kern" "$WORK/$id/include/kern" "$WORK/$id/tests"
	cp "$ROOT/include/kern/klog-hal-line.h" "$WORK/$id/include/kern/klog-hal-line.h"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/klog-hal-line-host-test.c" "$WORK/$id/tests/klog-hal-line-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -I"$WORK/$id/include" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/klog-hal-line-host-test.c" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: every character completes its line.
mutate M1 's/if \(character != .\\n. && slot->used < KLOG_HAL_LINE_BYTES\)\n\t\treturn 0;/if (0)\n\t\treturn 0;/'
# M2: a full slot does not end the line (the text runs on past the slot).
mutate M2 's/ && slot->used < KLOG_HAL_LINE_BYTES\)/)/'
# M3: lines are handed over in the order of the slots, not of the sequence.
mutate M3 's/if \(slot_before\(pool->slots\[index\]\.sequence, pool->slots\[best\]\.sequence\)\)\n\t\t\t\tbest = index;//'
# M4: the sequence is compared without the wrap (plain less-than).
mutate M4 's/distance = \(int32_t\)\(first - second\);\n\tif \(distance < 0\)\n\t\treturn 1;/if (first < second)\n\t\treturn 1;/'
# M5: a drained slot is not given back.
mutate M5 's/__atomic_store_n\(&slot->state, KLOG_HAL_SLOT_FREE, __ATOMIC_RELEASE\);//'
# M6: the lost characters are not counted.
mutate M6 's/\(void\)__atomic_fetch_add\(&pool->lost, 1U, __ATOMIC_RELAXED\);//'
# M7: the open value is read from zero (slot 0 is taken for no line).
mutate M7 's/if \(\*open == 0U\) \{/if (*open == 0U \&\& 0) {/'
# M8: a taken slot keeps the length of its previous line.
mutate M8 's/slot->used = 0;\n//'
# M9: the lost count is read, not taken.
mutate M9 's/\*lost = __atomic_exchange_n\(&pool->lost, 0U, __ATOMIC_ACQ_REL\);/*lost = __atomic_load_n(&pool->lost, __ATOMIC_ACQUIRE);/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
