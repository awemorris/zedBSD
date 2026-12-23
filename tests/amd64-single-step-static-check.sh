#!/bin/sh
# Static check of how the x86_64 task code keeps a tracer's step apart from the
# program's own trap flag.
#
#   sh tests/amd64-single-step-static-check.sh [ROOT]
#
# The host tests run the pure policy of src/hal/x86_64/debug-policy.c and the
# step, signal and register paths of src/hal/x86_64/task.c, but not the fork
# and the exec.  A step a tracer asked for and the program's own trap flag are
# recorded on the task: the step's flag is left out of the frame a signal
# handler saves, of the frame a fork copies and of the registers a debugger
# reads; a handler starts without the program's flag, a signal return and a
# register write record it again, and an exec forgets both.  This reads the
# sources.  Prints `ok: ...` or `FAIL: ...` per check and `PASS` or `FAIL`
# last; exits 1 on any failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
X=$ROOT/src/hal/x86_64
T=$X/task.c
fail=0

ok() { echo "ok: $1"; }
bad() { echo "FAIL: $1"; fail=1; }

# nocomments FILE: a C file without comments.
nocomments() {
	awk '
		{
			line = $0
			out = ""
			while (1) {
				if (incomment) {
					i = index(line, "*/")
					if (i == 0) { line = ""; break }
					line = substr(line, i + 2)
					incomment = 0
					continue
				}
				i = index(line, "/*")
				if (i == 0) break
				out = out substr(line, 1, i - 1)
				line = substr(line, i + 2)
				incomment = 1
			}
			print out line
		}' "$1"
}

# cfunc FILE NAME: one function of a C file, without comments, from the line that
# starts with its name to the closing brace in the first column.
cfunc() {
	nocomments "$1" | awk -v name="$2" '
		index($0, name "(") == 1 { f = 1 }
		f { print }
		f && /^}/ { exit }'
}

# first TEXT PATTERN: the number of the first line of the text that holds the fixed pattern, or 0.
first() {
	echo "$1" | grep -nF -- "$2" | head -n 1 | cut -d: -f1 | grep . || echo 0
}

# ordered WHAT TEXT A B: A and B are found in the text of one function, in this order.
ordered() {
	a=$(first "$2" "$3")
	b=$(first "$2" "$4")
	if [ "$a" -gt 0 ] && [ "$b" -gt "$a" ]; then ok "$1"; else bad "$1"; fi
}

# The task record has the two marks.
if nocomments "$X/task.h" | grep -q 'int single_step;'; then
	ok "the task records whether a step is asked for"
else
	bad "the task records whether a step is asked for"
fi
if nocomments "$X/task.h" | grep -q 'int program_trap;'; then
	ok "the task records the program's own trap flag"
else
	bad "the task records the program's own trap flag"
fi

# has WHAT TEXT PATTERN: the text of one function holds the fixed pattern.
has() {
	if [ "$(first "$2" "$3")" -gt 0 ]; then ok "$1"; else bad "$1"; fi
}

# The helpers apply the policy to the task's two marks.
body=$(cfunc "$T" task_program_flags)
has "the program's flags are what the policy gives" "$body" \
    'program_flags = amd64_debug_step_program_flags(task->single_step, task->program_trap, flags);'
body=$(cfunc "$T" task_copy_step_flags)
has "the copy helper takes the program's flags" "$body" 'copy->rflags = task_program_flags(task, copy->rflags);'
body=$(cfunc "$T" task_set_program_trap)
has "the live flags are what the policy gives" "$body" \
    'frame->rflags = amd64_debug_step_live_flags(task->single_step, task->program_trap, frame->rflags);'

# A step request takes the program's flag before the mark changes, records the
# mark and applies both to the live frame, and returns by IRETQ.
body=$(cfunc "$T" hal_task_set_single_step)
ordered "a step is refused without a frame before the mark is touched" "$body" 'if (frame == NULL)' 'task->single_step = 1;'
ordered "the program's flag is taken before the mark changes" "$body" \
    'flags = task_program_flags(task, frame->rflags);' 'task->single_step = 1;'
ordered "asking for a step comes before taking one back" "$body" 'task->single_step = 1;' 'task->single_step = 0;'
ordered "the live frame is set after the mark" "$body" 'task->single_step = 0;' \
    'task_set_program_trap(task, frame, (flags & AMD64_DEBUG_RFLAGS_TF) != 0ULL);'
ordered "a step asked for returns by IRETQ" "$body" 'task->single_step = 1;' 'frame->vector = INT_SYSCALL;'

# The frame a signal handler saves loses the trap flag of a step; the handler
# starts without the program's own one.
body=$(cfunc "$T" hal_task_signal_enter)
ordered "a signal entry drops the step from the saved frame after saving it" "$body" \
    'current_task->signal_frame[depth] = *frame;' \
    'task_copy_step_flags(&current_task->signal_frame[depth], current_task);'
ordered "a signal entry clears the program's flag after saving it" "$body" \
    'task_copy_step_flags(&current_task->signal_frame[depth], current_task);' \
    'task_set_program_trap(current_task, frame, 0);'
if [ "$(first "$body" 'task_copy_step_flags(frame')" -eq 0 ]; then
	ok "a signal entry leaves the live frame's step"
else
	bad "a signal entry leaves the live frame's step"
fi

# A signal return records the restored program's flag again.
body=$(cfunc "$T" hal_task_signal_return)
ordered "a signal return records the flag of the restored frame" "$body" \
    '*frame = current_task->signal_frame[depth];' \
    'task_set_program_trap(current_task, frame, (frame->rflags & AMD64_DEBUG_RFLAGS_TF) != 0ULL);'

# A forked child starts without the parent's step.
body=$(cfunc "$T" hal_task_fork_current)
ordered "a fork drops the step from the copied frame" "$body" \
    '*copy = *source;' \
    'task_copy_step_flags(copy, current_task);'
has "a forked child has no step asked of it" "$body" 'child->single_step = 0;'
has "a forked child has no recorded program flag" "$body" 'child->program_trap = 0;'

# An exec forgets both marks, whose trap flag the rebuilt frame no longer has.
body=$(cfunc "$T" hal_task_exec_current)
ordered "an exec forgets the step" "$body" 'hal_memset(frame, 0, sizeof(*frame));' 'current_task->single_step = 0;'
ordered "an exec forgets the program's flag" "$body" 'hal_memset(frame, 0, sizeof(*frame));' 'current_task->program_trap = 0;'

# A debugger reads and writes the program's own flag.
body=$(cfunc "$T" hal_task_get_user_gpregs)
has "a debugger reads the program's flags" "$body" 'registers->rflags = task_program_flags(task, frame->rflags);'
body=$(cfunc "$T" hal_task_set_user_gpregs)
ordered "a written flag is recorded as the program's" "$body" \
    'AMD64_USER_RFLAGS_FIXED;' \
    'task_set_program_trap(task, frame, (registers->rflags & AMD64_DEBUG_RFLAGS_TF) != 0ULL);'

# Nothing else writes the step mark: the two branches of a step request, a fork and an exec.
writes=$(nocomments "$T" | grep -Ec '(->|[.])single_step[[:space:]]*=[^=]')
if [ "$writes" -eq 4 ]; then
	ok "four writes to the mark"
else
	bad "$writes writes to the mark (want 4)"
fi

if [ "$fail" -ne 0 ]; then
	echo "FAIL"
	exit 1
fi
echo "PASS"
