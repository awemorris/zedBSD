#!/bin/sh
# Mutation check of tests/amd64-cr4-policy-host-test.c (the MCE step).
#
#   sh tests/amd64-cr4-policy-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/cr4-policy.c;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply or did not build.  The directories under WORKDIR are reused, never
# removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-cr4-policy-mut}
SRC=src/hal/x86_64/cr4-policy.c
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/src/hal/x86_64" "$WORK/$id/tests"
	cp "$ROOT/src/hal/x86_64/cr4-policy.h" "$WORK/$id/src/hal/x86_64/cr4-policy.h"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/amd64-cr4-policy-host-test.c" "$WORK/$id/tests/amd64-cr4-policy-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -I"$ROOT/include" \
	    "$WORK/$id/tests/amd64-cr4-policy-host-test.c" -o "$WORK/$id/test" \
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

# M1: the MCE step does not add the bit.
mutate M1 's/return current \| AMD64_CR4_MCE;/return current;/'
# M2: the MCE step adds the bit for a CPU without the exception.
mutate M2 's/\tif \(mce == 0\)\n\t\treturn current;\n//'
# M3: the compose step carries the firmware's MCE bit through.
mutate M3 's/#define CR4_LONG_MODE_KEEP \(AMD64_CR4_PAE \| AMD64_CR4_LA57\)/#define CR4_LONG_MODE_KEEP (AMD64_CR4_PAE | AMD64_CR4_LA57 | AMD64_CR4_MCE)/'
# M4: the MCE step drops every other bit.
mutate M4 's/return current \| AMD64_CR4_MCE;/return AMD64_CR4_MCE;/'
# M5: OSXSAVE is carried through the compose step.
mutate M5 's/#define CR4_LONG_MODE_KEEP \(AMD64_CR4_PAE \| AMD64_CR4_LA57\)/#define CR4_LONG_MODE_KEEP (AMD64_CR4_PAE | AMD64_CR4_LA57 | AMD64_CR4_OSXSAVE)/'
# M6: the compose step carries the firmware's FSGSBASE bit through.
mutate M6 's/#define CR4_LONG_MODE_KEEP \(AMD64_CR4_PAE \| AMD64_CR4_LA57\)/#define CR4_LONG_MODE_KEEP (AMD64_CR4_PAE | AMD64_CR4_LA57 | ((uint64_t)1 << 16))/'
# M7: the machine-check step also turns FSGSBASE on.
mutate M7 's/return current \| AMD64_CR4_MCE;/return current | AMD64_CR4_MCE | ((uint64_t)1 << 16);/'
# M8: the compose step requires FSGSBASE, as a kernel that uses WRGSBASE would.
mutate M8 's/#define CR4_KERNEL_REQUIRED \(AMD64_CR4_OSFXSR \| AMD64_CR4_OSXMMEXCPT\)/#define CR4_KERNEL_REQUIRED (AMD64_CR4_OSFXSR | AMD64_CR4_OSXMMEXCPT | ((uint64_t)1 << 16))/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
