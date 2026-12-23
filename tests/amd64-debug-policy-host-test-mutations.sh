#!/bin/sh
# Mutation check of tests/amd64-debug-policy-host-test.c.
#
#   sh tests/amd64-debug-policy-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/debug-policy.c
# or debug-policy.h; the test must FAIL for it.  The unmutated copy must
# PASS first, otherwise a KILLED says nothing.  Prints `Mn: KILLED` or
# `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived or did not apply or did not build, or if the unmutated copy
# fails.  The directories under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-debug-policy-mut}
SRC=src/hal/x86_64/debug-policy.c
HDR=src/hal/x86_64/debug-policy.h
mkdir -p "$WORK"
survived=0
n=0

# prepare ID: makes a copy of the sources and the test under WORK/ID.
prepare() {
	mkdir -p "$WORK/$1/src/hal/x86_64" "$WORK/$1/tests"
	cp "$ROOT/$HDR" "$WORK/$1/$HDR"
	cp "$ROOT/$SRC" "$WORK/$1/$SRC"
	cp "$ROOT/tests/amd64-debug-policy-host-test.c" "$WORK/$1/tests/amd64-debug-policy-host-test.c"
}

# build ID: builds the test of the copy; returns nonzero if it does not build.
build() {
	cc -std=gnu11 -O1 -Wall -Wextra -I"$ROOT/include" \
	    "$WORK/$1/tests/amd64-debug-policy-host-test.c" -o "$WORK/$1/test" \
	    >"$WORK/$1/build.log" 2>&1
}

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE in a copy and runs the test.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	prepare "$id"
	perl -0pi -e "$expr" "$WORK/$id/$file"
	if cmp -s "$ROOT/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! build "$id"; then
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

# The unmutated copy must build and pass.
prepare base
if ! build base; then
	echo "base: DID NOT BUILD"
	exit 1
fi
if ! timeout 60 "$WORK/base/test" >"$WORK/base/run.log" 2>&1; then
	echo "base: the test fails on the unmutated sources"
	cat "$WORK/base/run.log"
	exit 1
fi
echo "base: PASS"

# M1: a point hit does not turn the points off.
mutate M1 $SRC 's/\(status & AMD64_DEBUG_STATUS_POINTS\) != 0ULL;/(status & AMD64_DEBUG_STATUS_POINTS) == 0ULL;/'
# M2: the point mask lacks B3.
mutate M2 $HDR 's/AMD64_DEBUG_STATUS_POINTS   0x000000000000000fULL/AMD64_DEBUG_STATUS_POINTS   0x0000000000000007ULL/'
# M3: the event mask lacks BT, so BT is not cleared.
mutate M3 $HDR 's/AMD64_DEBUG_STATUS_EVENTS   0x000000000000e00fULL/AMD64_DEBUG_STATUS_EVENTS   0x000000000000600fULL/'
# M4: a step does not drop the trap flag.
mutate M4 $SRC 's/\t\taction->rflags_keep = ~AMD64_DEBUG_RFLAGS_TF;\n//'
# M5: the trap flag is dropped whatever the status says.
mutate M5 $SRC 's/action->rflags_keep = ~0ULL;\n\tif \(\(status & AMD64_DEBUG_STATUS_STEP\) != 0ULL\)\n\t\t//'
# M6: the status is written back as it was read.
mutate M6 $SRC 's/action->status = status & ~AMD64_DEBUG_STATUS_EVENTS;/action->status = status;/'
# M7: the spurious test is inverted.
mutate M7 $SRC 's/\(AMD64_DEBUG_STATUS_POINTS \| AMD64_DEBUG_STATUS_STEP\)\) == 0ULL;/(AMD64_DEBUG_STATUS_POINTS | AMD64_DEBUG_STATUS_STEP)) != 0ULL;/'
# M8: a step alone is spurious.
mutate M8 $SRC 's/\(AMD64_DEBUG_STATUS_POINTS \| AMD64_DEBUG_STATUS_STEP\)\) == 0ULL;/AMD64_DEBUG_STATUS_POINTS) == 0ULL;/'
# M9: a task with no points gets its stale control word.
mutate M9 $SRC 's/\tif \(point_count == 0U\)\n\t\treturn 0ULL;\n\n//'
# M10: a task with points gets zero.
mutate M10 $SRC 's/\treturn control;/\treturn 0ULL;/'
# M11: the condition on the point count is inverted.
mutate M11 $SRC 's/if \(point_count == 0U\)/if (point_count != 0U)/'
# M12: the lowest address of the debug stack is outside it.
mutate M12 $SRC 's/if \(rsp < base\)/if (rsp <= base)/'
# M13: the top of the debug stack is outside it.
mutate M13 $SRC 's/if \(rsp > top\)/if (rsp >= top)/'
# M14: the system-call entry is not exempt.
mutate M14 $SRC 's/\tif \(rip == entry\)\n\t\treturn 0;\n\n//'
# M15: every instruction but the system-call entry is exempt.
mutate M15 $SRC 's/if \(rip == entry\)/if (rip != entry)/'
# M16: the lower bound is not checked.
mutate M16 $SRC 's/\tif \(rsp < base\)\n\t\treturn 0;\n//'
# M17: the upper bound is not checked.
mutate M17 $SRC 's/\tif \(rsp > top\)\n\t\treturn 0;\n//'
# M18: a step turns the points off too.
mutate M18 $SRC 's/\(status & AMD64_DEBUG_STATUS_POINTS\) != 0ULL;/(status & (AMD64_DEBUG_STATUS_POINTS | AMD64_DEBUG_STATUS_STEP)) != 0ULL;/'
# M19: the step bit is BD instead of BS.
mutate M19 $HDR 's/AMD64_DEBUG_STATUS_STEP     0x0000000000004000ULL/AMD64_DEBUG_STATUS_STEP     0x0000000000002000ULL/'
# M20: the trap flag is bit 9.
mutate M20 $HDR 's/AMD64_DEBUG_RFLAGS_TF       0x0000000000000100ULL/AMD64_DEBUG_RFLAGS_TF       0x0000000000000200ULL/'
# M21: the status keeps the point bits and loses the others.
mutate M21 $SRC 's/status & ~AMD64_DEBUG_STATUS_EVENTS;/status \& ~(AMD64_DEBUG_STATUS_EVENTS | 0x10000ULL);/'
# M22: a switch does not look at the points this CPU holds.
mutate M22 $SRC 's/\tif \(loaded != 0U\)\n\t\treturn 1;\n\n//'
# M23: a switch does not look at the points of the arriving task.
mutate M23 $SRC 's/\tif \(point_count != 0U\)\n\t\treturn 1;\n\n//'
# M24: a switch never writes the debug registers.
mutate M24 $SRC 's/(amd64_debug_switch_loads\(\n\tunsigned loaded,\n\tunsigned point_count\)\n\{\n)/$1\treturn 0;\n/'

# M25: the program's view loses the trap flag whether a step is asked for or not.
mutate M25 $SRC 's/if \(single_step != 0 && program_trap == 0\)/if (program_trap == 0)/'
# M26: the live frame gets the trap flag whether anything asks for it or not.
mutate M26 $SRC 's/\tif \(single_step != 0 \|\| program_trap != 0\)\n\t\treturn flags \| AMD64_DEBUG_RFLAGS_TF;/\treturn flags | AMD64_DEBUG_RFLAGS_TF;/'
# M27: the program's view looks at the step the wrong way round.
mutate M27 $SRC 's/single_step != 0 && /single_step == 0 \&\& /'
# M28: the live frame looks at the step the wrong way round.
mutate M28 $SRC 's/single_step != 0 \|\| /single_step == 0 || /'
# M29: the program's view of a stepped task keeps the step's trap flag.
mutate M29 $SRC 's/\t\treturn flags & ~AMD64_DEBUG_RFLAGS_TF;/\t\treturn flags;/'
# M30: the live frame of a stepped task does not get the trap flag.
mutate M30 $SRC 's/return flags \| AMD64_DEBUG_RFLAGS_TF;/return flags;/'
# M31: the program's view loses a trap flag the program set itself.
mutate M31 $SRC 's/ && program_trap == 0\)/)/'
# M32: the live frame loses a trap flag the program set itself.
mutate M32 $SRC 's/ \|\| program_trap != 0\)/)/'
# M33: the live frame keeps a trap flag that nothing asks for.
mutate M33 $SRC 's/\n\treturn flags & ~AMD64_DEBUG_RFLAGS_TF;/\n\treturn flags;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
