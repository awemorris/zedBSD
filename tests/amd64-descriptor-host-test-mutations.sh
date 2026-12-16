#!/bin/sh
# Mutation check of tests/amd64-descriptor-host-test.c.
#
#   sh tests/amd64-descriptor-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/descriptor.c;
# the test must FAIL (or abort) for it.  The unmutated copy must pass first.
# Prints `Mn: KILLED` or `Mn: SURVIVED`; exits 1 if any mutation survived,
# did not apply or did not build.
# Nothing is removed: the copies stay in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-descriptor-mut}
SRC=src/hal/x86_64/descriptor.c
mkdir -p "$WORK"
survived=0

# build_run ID: builds the test against the copy of ID and runs it.
# Returns 0 when it passes, 1 when it fails, 2 when it did not build.
build_run() {
	id=$1
	if ! cc -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-type-limits \
	    -Wno-unused-function \
	    -I"$ROOT" -I"$ROOT/include" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/amd64-descriptor-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		return 2
	fi
	timeout 300 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1
}

# prepare ID: copies the sources of the test into WORK/ID.
prepare() {
	id=$1
	mkdir -p "$WORK/$id/src/hal" "$WORK/$id/tests"
	cp -r "$ROOT/src/hal/x86_64" "$WORK/$id/src/hal/"
	cp "$ROOT/tests/amd64-descriptor-host-test.c" "$WORK/$id/tests/"
}

# The unmutated copy passes.
prepare M0
build_run M0
if [ $? -ne 0 ]; then
	echo "M0: the unmutated test does not pass (see $WORK/M0)"
	exit 1
fi
echo "M0: PASS"

# mutate ID PERL-EXPRESSION: applies the expression to a copy and runs the test.
mutate() {
	id=$1
	expr=$2
	prepare "$id"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	build_run "$id"
	case $? in
	0)
		echo "$id: SURVIVED"
		survived=$((survived + 1))
		;;
	2)
		echo "$id: DID NOT BUILD (see $WORK/$id/build.log)"
		survived=$((survived + 1))
		;;
	*)
		echo "$id: KILLED ($(grep -m1 -E '^(FAIL|HAL_FATAL|FAILED)|ERROR|runtime error' "$WORK/$id/run.log" | sed 's|[^ ]*/tests/||' | cut -c1-110))"
		;;
	esac
}

# M1: prepare makes new stacks on every call, whatever it already holds.
mutate M1 's/\t\tif \(ist_bottoms\[cpu\]\[index\] != 0\)\n\t\t\tcontinue;\n//'
# M2: IST2 uses the stack of IST1.
mutate M2 's/state->tss\.ist2 = ist_bottoms\[cpu\]\[1\]/state->tss.ist2 = ist_bottoms[cpu][0]/'
# M3: IST1 names the bottom of its stack, not the top.
mutate M3 's/state->tss\.ist1 = ist_bottoms\[cpu\]\[0\] \+ AMD64_STACK_SIZE;/state->tss.ist1 = ist_bottoms[cpu][0];/'
# M4: init does not check that the stacks were prepared.
mutate M4 's/\t\tif \(cpu >= AMD64_SMP_MAX_CPUS \|\| ist_bottoms\[cpu\]\[index\] == 0\)\n\t\t\tHAL_FATAL\("amd64 exception stacks not prepared"\);\n/\t\t(void)index;\n/'
# M5: the debug-stack bounds report the wrong bottom.
mutate M5 's/\*base = ist_bottoms\[cpu\]\[3\];/*base = ist_bottoms[cpu][2];/'
# M6: prepare accepts a CPU the table has no room for.
mutate M6 's/\tif \(cpu >= AMD64_SMP_MAX_CPUS\)\n\t\treturn HAL_ERR_INVALID;\n//'
# M7: prepare forgets what it made when a later stack fails.
mutate M7 's/\t\tif \(error != HAL_OK\)\n\t\t\treturn error;\n(\t\tist_bottoms)/\t\tif (error != HAL_OK) {\n\t\t\tmemset(ist_bottoms[cpu], 0, sizeof(ist_bottoms[cpu]));\n\t\t\treturn error;\n\t\t}\n$1/'
# M8: init takes the stacks of CPU 0 whatever CPU it runs on.
mutate M8 's/state->tss\.ist4 = ist_bottoms\[cpu\]\[3\]/state->tss.ist4 = ist_bottoms[0][3]/'

[ "$survived" -eq 0 ]
