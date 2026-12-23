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
mutate M1 's/if \(enable\)\n\t\ttask->single_step = 1;/if (!enable)\n\t\ttask->single_step = 1;/'
# M2: a signal return records the flag on the outermost handler's return alone.
mutate M2 's/(\ttask_set_program_trap\(current_task, frame, \(frame->rflags)/\tif (depth == 0U)\n\t$1/'
# M3: a signal return does not set the flags of the restored frame.
mutate M3 's/\ttask_set_program_trap\(current_task, frame, \(frame->rflags[^\n]*\n//'
# M4: a signal entry keeps the step's trap flag in the saved frame.
mutate M4 's/\ttask_copy_step_flags\(&current_task->signal_frame\[depth\], current_task\);\n//'
# M5: a signal entry takes the trap flag out of the live frame instead.
mutate M5 's/task_copy_step_flags\(&current_task->signal_frame\[depth\], /task_copy_step_flags(frame, /'
# M6: taking a step back leaves the record.
mutate M6 's/else\n\t\ttask->single_step = 0;/else\n\t\t(void)0;/'
# M7: a request without a user frame records the step before it is refused.
mutate M7 's/(\/\* Requires a task with a user frame\. \*\/\n\tframe = task_user_frame\(task\);\n\tif \(frame == NULL\))\n\t\treturn -1;/$1 {\n\t\ttask->single_step = enable;\n\t\treturn -1;\n\t}/'
# M8: a signal entry drops the trap flag of the program from the saved frame too.
mutate M8 's/task_copy_step_flags\(&current_task->signal_frame\[depth\], current_task\);/current_task->signal_frame[depth].rflags &= ~AMD64_DEBUG_RFLAGS_TF;/'
# M9: a signal entry leaves the program's trap flag on in the handler.
mutate M9 's/\ttask_set_program_trap\(current_task, frame, 0\);\n//'
# M10: a signal entry clears the program's flag before the frame is saved.
mutate M10 's/(\tcurrent_task->signal_frame\[depth\] = \*frame;\n)(.*?)(\ttask_set_program_trap\(current_task, frame, 0\);\n)/$3$1$2/s'
# M11: a signal entry drops the live trap flag whether a step is asked for or not.
mutate M11 's/task_set_program_trap\(current_task, frame, 0\);/frame->rflags &= ~AMD64_DEBUG_RFLAGS_TF;\n\tcurrent_task->program_trap = 0;/'
# M12: a step request takes the program's flag after the mark changes.
mutate M12 's/(\tflags = task_program_flags\(task, frame->rflags\);\n)(.*?)(\t\ttask->single_step = 0;\n)/$2$3\n$1/s'
# M13: taking a step back drops the trap flag whatever the program had.
mutate M13 's/(\ttask_set_program_trap\(task, frame, \(flags & AMD64_DEBUG_RFLAGS_TF\) != 0ULL\);\n)/$1\tif (!enable)\n\t\tframe->rflags &= ~AMD64_DEBUG_RFLAGS_TF;\n/'
# M14: a step request does not record the program's flag.
mutate M14 's/task_set_program_trap\(task, frame, \(flags & AMD64_DEBUG_RFLAGS_TF\) != 0ULL\);/frame->rflags = amd64_debug_step_live_flags(task->single_step, (flags & AMD64_DEBUG_RFLAGS_TF) != 0ULL, frame->rflags);/'
# M15: a signal return sets the trap flag without recording the program's.
mutate M15 's/task_set_program_trap\(current_task, frame, \(frame->rflags & AMD64_DEBUG_RFLAGS_TF\) != 0ULL\);/frame->rflags = amd64_debug_step_live_flags(current_task->single_step, (frame->rflags & AMD64_DEBUG_RFLAGS_TF) != 0ULL, frame->rflags);/'
# M16: a signal return joins an old record to the restored flag.
mutate M16 's/task_set_program_trap\(current_task, frame, \(frame->rflags & AMD64_DEBUG_RFLAGS_TF\) != 0ULL\);/task_set_program_trap(current_task, frame, current_task->program_trap || (frame->rflags & AMD64_DEBUG_RFLAGS_TF) != 0ULL);/'
# M17: a signal return only sets the trap flag while a step is asked for.
mutate M17 's/task_set_program_trap\(current_task, frame, \(frame->rflags & AMD64_DEBUG_RFLAGS_TF\) != 0ULL\);/if (current_task->single_step != 0)\n\t\tframe->rflags |= AMD64_DEBUG_RFLAGS_TF;/'
# M18: a debugger reads the raw flags.
mutate M18 's/registers->rflags = task_program_flags\(task, frame->rflags\);/registers->rflags = frame->rflags;/'
# M19: a register write sets the trap flag without recording the program's.
mutate M19 's/task_set_program_trap\(task, frame, \(registers->rflags & AMD64_DEBUG_RFLAGS_TF\) != 0ULL\);/frame->rflags = amd64_debug_step_live_flags(task->single_step, (registers->rflags & AMD64_DEBUG_RFLAGS_TF) != 0ULL, frame->rflags);/'
# M20: a register write records the flag but lets the step's one go.
mutate M20 's/task_set_program_trap\(task, frame, \(registers->rflags & AMD64_DEBUG_RFLAGS_TF\) != 0ULL\);/task->program_trap = (registers->rflags & AMD64_DEBUG_RFLAGS_TF) != 0ULL;/'
# M21: a step keeps the return path of the system call.
mutate M21 's/\tif \(enable\)\n\t\tframe->vector = INT_SYSCALL;\n//'
# M22: the return path changes only when the step was not already asked for.
mutate M22 's/\tif \(enable\)\n\t\tframe->vector = INT_SYSCALL;\n//; s/(\t\/\* Records the request on the task\. \*\/\n)/\tif (enable && task->single_step == 0)\n\t\tframe->vector = INT_SYSCALL;\n\n$1/'
# M23: taking a step back changes the return path too.
mutate M23 's/\tif \(enable\)\n\t\tframe->vector = INT_SYSCALL;/\tframe->vector = INT_SYSCALL;/'
# M24: the request is read from the live frame's trap flag.
mutate M24 's/\*enable = task->single_step;/(void)task;\n\t*enable = (frame->rflags & AMD64_DEBUG_RFLAGS_TF) != 0ULL;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
