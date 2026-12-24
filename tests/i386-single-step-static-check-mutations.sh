#!/bin/sh
# Mutation check of tests/i386-single-step-static-check.sh.
#
#   sh tests/i386-single-step-static-check-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the sources the check reads;
# the check must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply.  The directories under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/i386-single-step-static-mut}
mkdir -p "$WORK"
survived=0
n=0

I=src/hal/i386/int.c
T=src/hal/i386/task.c
H=src/hal/i386/task.h
D=src/hal/i386/debug.c
FILES="$I $T $H $D"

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
	if sh "$ROOT/tests/i386-single-step-static-check.sh" "$WORK/$id" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$WORK/$id/run.log") checks failed)"
	fi
}

# The unmutated copy must pass; otherwise a KILLED below says nothing.
copy base
if ! sh "$ROOT/tests/i386-single-step-static-check.sh" "$WORK/base" >"$WORK/base/run.log" 2>&1; then
	echo "base: the check fails on the unmutated sources"
	grep '^FAIL' "$WORK/base/run.log"
	exit 1
fi
echo "base: PASS"

# M1: the debug exception is not reported as a step.
mutate M1 $I 's/\tif \(vector == 1\)\n\t\treturn HAL_TRAP_CAUSE_SINGLE_STEP;\n//'
# M2: another vector is reported as a step.
mutate M2 $I 's/if \(vector == 1\)\n/if (vector == 2)\n/'
# M3: a signal entry keeps the step's trap flag in the saved frame.
mutate M3 $T 's/\ttask_copy_step_flags\(&running_task->signal_frame\[depth\], running_task\);\n//'
# M4: a signal entry takes the trap flag out of the live frame instead.
mutate M4 $T 's/task_copy_step_flags\(&running_task->signal_frame\[depth\], /task_copy_step_flags(frame, /'
# M5: a signal entry drops the step before the frame is saved, which brings it back.
mutate M5 $T 's/(\trunning_task->signal_frame\[depth\] = \*frame;\n)(.*?)(\ttask_copy_step_flags\(&running_task->signal_frame\[depth\], running_task\);\n)/$3$1$2/s'
# M6: a signal entry clears the program's flag before the frame is saved.
mutate M6 $T 's/(\trunning_task->signal_frame\[depth\] = \*frame;\n)(.*?)(\ti386_task_set_program_trap\(running_task, frame, 0\);\n)/$3$1$2/s'
# M7: a signal entry leaves the program's flag on in the handler.
mutate M7 $T 's/\ti386_task_set_program_trap\(running_task, frame, 0\);\n//'
# M8: a signal return does not record the flag of the restored frame.
mutate M8 $T 's/\ti386_task_set_program_trap\(running_task, frame, \(frame->eflags[^\n]*\n//'
# M9: a signal return records the flag before the frame is restored over it.
mutate M9 $T 's/(\t\*frame = running_task->signal_frame\[depth\];\n)(.*?)(\ti386_task_set_program_trap\(running_task, frame, \(frame->eflags[^\n]*\n)/$3$1$2/s'
# M10: a fork copies the parent's trap flag.
mutate M10 $T 's/resume->initial.user.eflags = i386_task_program_flags\(running_task, source->eflags\);/resume->initial.user.eflags = source->eflags;/'
# M11: a forked child takes the parent's mark.
mutate M11 $T 's/child->single_step = 0;/child->single_step = running_task->single_step;/'
# M12: a forked child takes the parent's recorded program flag.
mutate M12 $T 's/child->program_trap = 0;/child->program_trap = running_task->program_trap;/'
# M13: an exec keeps the mark.
mutate M13 $T 's/\trunning_task->single_step = 0;\n//'
# M14: an exec keeps the recorded program flag.
mutate M14 $T 's/\trunning_task->program_trap = 0;\n//'
# M15: the copy helper does not take the program's flags.
mutate M15 $T 's/copy->eflags = i386_task_program_flags\(task, copy->eflags\);/(void)task;/'
# M16: a new task record is not cleared.
mutate M16 $T 's/\thal_memset\(task, 0, sizeof\(\*task\)\);\n(\ttask->space = space;\n)/$1/'
# M17: a debugger reads the raw flags.
mutate M17 $D 's/registers->eflags = i386_task_program_flags\(task, frame->eflags\);/registers->eflags = frame->eflags;/'
# M18: the program's view takes out its own flag too.
mutate M18 $D 's/ && task->program_trap == 0\)/)/'
# M19: the live frame loses the program's flag.
mutate M19 $D 's/ \|\| task->program_trap != 0\)/)/'
# M20: the live frame keeps a flag that nothing asks for.
mutate M20 $D 's/\t\tframe->eflags &= ~\(uint32_t\)EFLAGS_TF;/\t\tframe->eflags |= 0U;/'
# M21: a step request takes the program's flag after the mark changes.
mutate M21 $D 's/(\tflags = i386_task_program_flags\(task, frame->eflags\);\n)(.*?)(\t\ttask->single_step = 0;\n)/$2$3\n$1/s'
# M22: the request is read from the live frame.
mutate M22 $D 's/\*enable = task->single_step;/*enable = (frame->eflags \& EFLAGS_TF) != 0;/'
# M23: the task record loses the program's flag.
mutate M23 $H 's/\tint program_trap;\n//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
