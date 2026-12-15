#!/bin/sh
# Mutation check of tests/vm-data-limit-host-test.c.
#
#   sh tests/vm-data-limit-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm/vm-data-limit.c; the
# test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`; exits 1 if any
# mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/bug723/vm-data-limit-mut}
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	cp "$ROOT/src/kern/vm/vm-data-limit.c" "$WORK/$id/vm-data-limit.c"
	perl -0pi -e "$expr" "$WORK/$id/vm-data-limit.c"
	if cmp -s "$ROOT/src/kern/vm/vm-data-limit.c" "$WORK/$id/vm-data-limit.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -I"$ROOT/include" "$WORK/$id/vm-data-limit.c" \
	    "$ROOT/tests/vm-data-limit-host-test.c" -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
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

# M1: the room is compared by the sum, which wraps around.
mutate M1 's/if \(add > limit - used\)/if (used + add > limit)/'
# M2: the main stack counts.
mutate M2 's/\tif \(\(flags & VM_REGION_STACK\) != 0\)\n\t\treturn 0;\n//'
# M3: a shared mapping counts.
mutate M3 's/\tif \(\(flags & VM_REGION_SHARED\) != 0\)\n\t\treturn 0;\n//'
# M4: adding nothing is refused when the limit is below what is counted.
mutate M4 's/\tif \(add == 0\)\n\t\treturn 1;\n//'
# M5: a limit below what is counted allows growth.
mutate M5 's/\tif \(used > limit\)\n\t\treturn 0;\n//'

echo "mutations: $n, survived or not applied: $survived"
[ "$survived" -eq 0 ]
