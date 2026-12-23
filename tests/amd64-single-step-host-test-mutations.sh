#!/bin/sh
# Mutation check of tests/amd64-single-step-host-test.c.
#
#   sh tests/amd64-single-step-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/task.c; the
# test must FAIL for it.  The unmutated copy must PASS first, otherwise a
# KILLED says nothing.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived or did not apply or did
# not build, or if the unmutated copy fails.  The directories under WORKDIR
# are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-single-step-mut}
T=src/hal/x86_64/task.c
FILES="$T src/hal/x86_64/task.h src/hal/x86_64/debug-policy.c src/hal/x86_64/debug-policy.h tests/amd64-single-step-host-test.c"
mkdir -p "$WORK"
survived=0
n=0

# copy ID: makes a copy of the sources and the test under WORK/ID.
copy() {
	mkdir -p "$WORK/$1/src/hal/x86_64" "$WORK/$1/tests"
	for f in $FILES; do
		cp "$ROOT/$f" "$WORK/$1/$f"
	done
}

# run ID: builds and runs the test of the copy.
run() {
	sh "$ROOT/tests/amd64-single-step-host-test.sh" "$WORK/$1" "$WORK/$1/out" \
	    >"$WORK/$1/run.log" 2>&1
}

# mutate ID PERL-EXPRESSION: applies the expression to task.c in a copy and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	copy "$id"
	perl -0pi -e "$expr" "$WORK/$id/$T"
	if cmp -s "$ROOT/$T" "$WORK/$id/$T"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	run "$id"
	status=$?
	if [ "$status" -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif [ "$status" -eq 2 ]; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$WORK/$id/run.log") checks failed)"
	fi
}

# The unmutated copy must build and pass.
copy base
if ! run base; then
	echo "base: the test fails on the unmutated sources"
	cat "$WORK/base/run.log"
	exit 1
fi
echo "base: PASS"

# M1: asking for a step and taking it back are exchanged.
mutate M1 's/if \(enable\) \{\n\t\ttask->single_step = 1;/if (!enable) {\n\t\ttask->single_step = 1;/'
# M2: a signal return does not set the step again on the outermost handler's return.
mutate M2 's/(\tframe->rflags = amd64_debug_step_return_flags\()/\tif (depth == 0U)\n\t$1/'
# M3: a signal return does not set the step again.
mutate M3 's/\tframe->rflags = amd64_debug_step_return_flags\(current_task->single_step, frame->rflags\);\n//'
# M4: a signal entry keeps the trap flag in the saved frame.
mutate M4 's/\ttask_copy_step_flags\(&current_task->signal_frame\[depth\], current_task->single_step\);\n//'
# M5: a signal entry takes the trap flag out of the live frame instead.
mutate M5 's/task_copy_step_flags\(&current_task->signal_frame\[depth\], /task_copy_step_flags(frame, /'
# M6: taking a step back leaves the record.
mutate M6 's/\t\ttask->single_step = 0;\n(\t\tframe->rflags &= ~AMD64_RFLAGS_TRAP;)/$1/'
# M7: a request without a user frame records the step before it is refused.
mutate M7 's/(\t\/\* Requires a task with a user frame\. \*\/\n\tframe = task_user_frame\(task\);\n)/\ttask->single_step = enable;\n\n$1/'
# M8: a signal entry drops the trap flag of the program too.
mutate M8 's/(\t\/\* The policy keeps a trap flag the program set itself\. \*\/\n)/\tsingle_step = 1;\n$1/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
