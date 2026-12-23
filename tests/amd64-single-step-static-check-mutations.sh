#!/bin/sh
# Mutation check of tests/amd64-single-step-static-check.sh.
#
#   sh tests/amd64-single-step-static-check-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the sources the check reads;
# the check must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply.  The directories under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-single-step-static-mut}
mkdir -p "$WORK"
survived=0
n=0

T=src/hal/x86_64/task.c
H=src/hal/x86_64/task.h
FILES="$T $H"

# copy ID: makes a copy of the sources under WORK/ID.
copy() {
	for f in $FILES; do
		mkdir -p "$WORK/$1/$(dirname "$f")"
		cp "$ROOT/$f" "$WORK/$1/$f"
	done
}

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE in a copy of the tree and runs the check.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	copy "$id"
	perl -0pi -e "$expr" "$WORK/$id/$file"
	if cmp -s "$ROOT/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/amd64-single-step-static-check.sh" "$WORK/$id" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$WORK/$id/run.log") checks failed)"
	fi
}

# The unmutated copy must pass; otherwise a KILLED below says nothing.
copy base
if ! sh "$ROOT/tests/amd64-single-step-static-check.sh" "$WORK/base" >"$WORK/base/run.log" 2>&1; then
	echo "base: the check fails on the unmutated sources"
	grep '^FAIL' "$WORK/base/run.log"
	exit 1
fi
echo "base: PASS"

# M1: asking for a step does not record the mark.
mutate M1 $T 's/\t\ttask->single_step = 1;\n//'
# M2: taking a step back leaves the mark.
mutate M2 $T 's/\t\ttask->single_step = 0;\n(\t\tframe->rflags &= ~AMD64_RFLAGS_TRAP;)/$1/'
# M3: a signal entry keeps the trap flag in the saved frame.
mutate M3 $T 's/\ttask_copy_step_flags\(&current_task->signal_frame\[depth\], current_task->single_step\);\n//'
# M4: a signal entry takes the trap flag out of the live frame instead.
mutate M4 $T 's/task_copy_step_flags\(&current_task->signal_frame\[depth\], /task_copy_step_flags(frame, /'
# M5: a signal entry drops the step before the frame is saved, which brings it back.
mutate M5 $T 's/(\tcurrent_task->signal_frame\[depth\] = \*frame;\n)(.*?)(\ttask_copy_step_flags\(&current_task->signal_frame\[depth\], current_task->single_step\);\n)/$3$1$2/s'
# M6: a signal entry ignores the mark.
mutate M6 $T 's/(task_copy_step_flags\(&current_task->signal_frame\[depth\], )current_task->single_step\)/${1}0)/'
# M7: a signal return does not set the step again.
mutate M7 $T 's/\tframe->rflags = amd64_debug_step_return_flags\(current_task->single_step, frame->rflags\);\n//'
# M8: a signal return ignores the mark.
mutate M8 $T 's/amd64_debug_step_return_flags\(current_task->single_step, /amd64_debug_step_return_flags(0, /'
# M9: a signal return sets the step before the frame is restored over it.
mutate M9 $T 's/(\t\*frame = current_task->signal_frame\[depth\];\n)(.*?)(\tframe->rflags = amd64_debug_step_return_flags\(current_task->single_step, frame->rflags\);\n)/$3$1$2/s'
# M10: a fork copies the parent's trap flag.
mutate M10 $T 's/\ttask_copy_step_flags\(copy, current_task->single_step\);\n//'
# M11: a forked child takes the parent's mark.
mutate M11 $T 's/child->single_step = 0;/child->single_step = current_task->single_step;/'
# M12: an exec keeps the mark.
mutate M12 $T 's/\tcurrent_task->single_step = 0;\n//'
# M13: the copy helper does not take the policy's flags.
mutate M13 $T 's/copy->rflags = amd64_debug_step_copy_flags\(single_step, copy->rflags\);/(void)single_step;/'
# M14: a fork ignores the mark.
mutate M14 $T 's/task_copy_step_flags\(copy, current_task->single_step\)/task_copy_step_flags(copy, 0)/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
