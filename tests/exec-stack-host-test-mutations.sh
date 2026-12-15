#!/bin/sh
# Mutation check of tests/exec-stack-host-test.c (BUG-816).
#
#   sh tests/exec-stack-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of include/kern/exec-stack.h or
# src/kern/exec-stack.c; the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/exec-stack-mut}
mkdir -p "$WORK"
survived=0
n=0

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE (h or c) and runs the test.
mutate() {
	id=$1
	which=$2
	expr=$3
	n=$((n + 1))
	mkdir -p "$WORK/$id/kern"
	cp "$ROOT/include/kern/exec-stack.h" "$WORK/$id/kern/exec-stack.h"
	cp "$ROOT/src/kern/exec-stack.c" "$WORK/$id/exec-stack.c"
	if [ "$which" = h ]; then
		target="$WORK/$id/kern/exec-stack.h"
	else
		target="$WORK/$id/exec-stack.c"
	fi
	perl -0pi -e "$expr" "$target"
	if { [ "$which" = h ] && cmp -s "$ROOT/include/kern/exec-stack.h" "$target"; } ||
	    { [ "$which" = c ] && cmp -s "$ROOT/src/kern/exec-stack.c" "$target"; }; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -Wall -Wextra -DKERN_USER_ABI_LP64 -I"$WORK/$id" -I"$ROOT/include" \
	    "$WORK/$id/exec-stack.c" "$ROOT/tests/exec-stack-host-test.c" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: the default soft limit goes back to 1 MiB (the original bug).
mutate M1 h 's/(EXEC_STACK_DEFAULT_SIZE\t\t)\(8U/$1(1U/'
# M2: the cap is dropped (an infinite or huge soft limit is not held to the most).
mutate M2 c 's/\tif \(size > EXEC_STACK_RESERVE_MAX\)\n\t\tsize = EXEC_STACK_RESERVE_MAX;\n//'
# M3: the clamp to the least stack is dropped.
mutate M3 c 's/\tif \(size < EXEC_STACK_MIN\)\n\t\tsize = EXEC_STACK_MIN;\n//'
# M4: the cut to the address space budget is dropped.
mutate M4 c 's/\tif \(size > available\)\n\t\tsize = available;\n//'
# M5: the size is not rounded up to a page.
mutate M5 c 's/\tsize = \(size \+ KERN_PAGE_SIZE - 1U\) & ~\(uint64_t\)\(KERN_PAGE_SIZE - 1U\);\n//'
# M6: the most goes up to 512 MiB.
mutate M6 h 's/(EXEC_STACK_RESERVE_MAX\t\t)\(64U/$1(512U/'
# M7: a budget that cannot hold the least stack is not an error.
mutate M7 c 's/\tif \(size < EXEC_STACK_MIN\)\n\t\treturn ENOMEM;\n//'
# M8: the guard is not taken from the budget.
mutate M8 c 's/available = address_budget - EXEC_STACK_GUARD_SIZE;/available = address_budget;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
