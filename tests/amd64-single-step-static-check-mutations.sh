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
mutate M1 $T 's/if \(enable\)\n\t\ttask->single_step = 1;/if (enable)\n\t\t(void)0;/'
# M2: taking a step back leaves the mark.
mutate M2 $T 's/\t\ttask->single_step = 0;/\t\t(void)0;/'
# M3: a signal entry keeps the step's trap flag in the saved frame.
mutate M3 $T 's/\ttask_copy_step_flags\(&current_task->signal_frame\[depth\], current_task\);\n//'
# M4: a signal entry takes the trap flag out of the live frame instead.
mutate M4 $T 's/task_copy_step_flags\(&current_task->signal_frame\[depth\], /task_copy_step_flags(frame, /'
# M5: a signal entry drops the step before the frame is saved, which brings it back.
mutate M5 $T 's/(\tcurrent_task->signal_frame\[depth\] = \*frame;\n)(.*?)(\ttask_copy_step_flags\(&current_task->signal_frame\[depth\], current_task\);\n)/$3$1$2/s'
# M6: a signal entry clears the program's flag before the frame is saved.
mutate M6 $T 's/(\tcurrent_task->signal_frame\[depth\] = \*frame;\n)(.*?)(\ttask_set_program_trap\(current_task, frame, 0\);\n)/$3$1$2/s'
# M7: a signal return does not record the flag of the restored frame.
mutate M7 $T 's/\ttask_set_program_trap\(current_task, frame, \(frame->rflags[^\n]*\n//'
# M8: a signal return sets the step's flag without recording the program's.
mutate M8 $T 's/task_set_program_trap\(current_task, frame, \(frame->rflags & AMD64_DEBUG_RFLAGS_TF\) != 0ULL\);/frame->rflags = amd64_debug_step_live_flags(current_task->single_step, 0, frame->rflags);/'
# M9: a signal return records the flag before the frame is restored over it.
mutate M9 $T 's/(\t\*frame = current_task->signal_frame\[depth\];\n)(.*?)(\ttask_set_program_trap\(current_task, frame, \(frame->rflags[^\n]*\n)/$3$1$2/s'
# M10: a fork copies the parent's trap flag.
mutate M10 $T 's/\ttask_copy_step_flags\(copy, current_task\);\n//'
# M11: a forked child takes the parent's mark.
mutate M11 $T 's/child->single_step = 0;/child->single_step = current_task->single_step;/'
# M12: an exec keeps the mark.
mutate M12 $T 's/\tcurrent_task->single_step = 0;\n//'
# M13: the copy helper does not take the program's flags.
mutate M13 $T 's/copy->rflags = task_program_flags\(task, copy->rflags\);/(void)task;/'
# M14: a fork copies the flags with the child's marks instead of the parent's.
mutate M14 $T 's/task_copy_step_flags\(copy, current_task\)/task_copy_step_flags(copy, child)/'
# M15: a forked child takes the parent's recorded program flag.
mutate M15 $T 's/child->program_trap = 0;/child->program_trap = current_task->program_trap;/'
# M16: an exec keeps the recorded program flag.
mutate M16 $T 's/\tcurrent_task->program_trap = 0;\n//'
# M17: a signal entry leaves the program's flag on in the handler.
mutate M17 $T 's/\ttask_set_program_trap\(current_task, frame, 0\);\n//'
# M18: a debugger reads the raw flags.
mutate M18 $T 's/registers->rflags = task_program_flags\(task, frame->rflags\);/registers->rflags = frame->rflags;/'
# M19: a register write does not record the program's flag.
mutate M19 $T 's/\ttask_set_program_trap\(task, frame, \(registers->rflags[^\n]*\n//'
# M20: a step does not return by IRETQ.
mutate M20 $T 's/\tif \(enable\)\n\t\tframe->vector = INT_SYSCALL;\n//'
# M21: the program's flags helper does not ask the policy.
mutate M21 $T 's/program_flags = amd64_debug_step_program_flags\([^\n]*\);/program_flags = flags;/'
# M22: the live flags helper does not ask the policy.
mutate M22 $T 's/frame->rflags = amd64_debug_step_live_flags\(task->single_step, task->program_trap, frame->rflags\);/(void)frame;/'
# M23: a step request takes the program's flag after the mark changes.
mutate M23 $T 's/(\tflags = task_program_flags\(task, frame->rflags\);\n)(.*?)(\t\ttask->single_step = 0;\n)/$2$3\n$1/s'
# M24: the task record loses the program's flag.
mutate M24 $H 's/\tint program_trap;\n//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
