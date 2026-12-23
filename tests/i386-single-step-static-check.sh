#!/bin/sh
# Static check of how the i386 code reports a single step and keeps a tracer's
# step apart from the program's own trap flag.
#
#   sh tests/i386-single-step-static-check.sh [ROOT]
#
# The host test runs the debugger's side (src/hal/i386/debug.c); the signal,
# fork and exec paths of src/hal/i386/task.c and the trap cause of
# src/hal/i386/int.c are run by no host test.  The debug exception (vector 1)
# is reported as a single step.  A step a tracer asked for and the program's own
# trap flag are recorded on the task: the step's flag is left out of the frame
# a signal handler saves and of the frame a fork copies; a handler starts
# without the program's flag, a signal return records it again, and an exec
# forgets both.  This reads the sources.  Prints `ok: ...` or `FAIL: ...` per
# check and `PASS` or `FAIL` last; exits 1 on any failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
X=$ROOT/src/hal/i386
T=$X/task.c
D=$X/debug.c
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

# has WHAT TEXT PATTERN: the text of one function holds the fixed pattern.
has() {
	if [ "$(first "$2" "$3")" -gt 0 ]; then ok "$1"; else bad "$1"; fi
}

# The debug exception is a single step: the return is the line under the test.
body=$(cfunc "$X/int.c" trap_cause)
cond=$(first "$body" 'if (vector == 1)')
ret=$(first "$body" 'return HAL_TRAP_CAUSE_SINGLE_STEP;')
if [ "$cond" -gt 0 ] && [ "$ret" -eq "$((cond + 1))" ]; then
	ok "vector 1 is reported as a single step"
else
	bad "vector 1 is reported as a single step"
fi

# The task record has the two marks, and a new task starts with both clear.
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
body=$(cfunc "$T" hal_task_create)
has "a new task starts with a cleared record" "$body" 'hal_memset(task, 0, sizeof(*task));'

# The helpers apply the rules to the two marks.
body=$(cfunc "$D" i386_task_program_flags)
ordered "the program's view takes out the step's flag alone" "$body" \
    'if (task->single_step != 0 && task->program_trap == 0)' 'return flags & ~(uint32_t)EFLAGS_TF;'
body=$(cfunc "$D" i386_task_set_program_trap)
ordered "the live frame has the flag while either asks for it" "$body" \
    'if (task->single_step != 0 || task->program_trap != 0)' 'frame->eflags |= (uint32_t)EFLAGS_TF;'
ordered "the live frame has no flag while neither asks for it" "$body" \
    'frame->eflags |= (uint32_t)EFLAGS_TF;' 'frame->eflags &= ~(uint32_t)EFLAGS_TF;'
body=$(cfunc "$T" task_copy_step_flags)
has "the copy helper takes the program's flags" "$body" 'copy->eflags = i386_task_program_flags(task, copy->eflags);'

# The debugger reads the program's flags and asks for a step through the record.
body=$(cfunc "$D" hal_task_get_user_gpregs)
has "a debugger reads the program's flags" "$body" 'registers->eflags = i386_task_program_flags(task, frame->eflags);'
body=$(cfunc "$D" hal_task_set_single_step)
ordered "the program's flag is taken before the mark changes" "$body" \
    'flags = i386_task_program_flags(task, frame->eflags);' 'task->single_step = 1;'
ordered "the live frame is set after the mark" "$body" 'task->single_step = 0;' \
    'i386_task_set_program_trap(task, frame, (flags & EFLAGS_TF) != 0U);'
body=$(cfunc "$D" hal_task_get_single_step)
has "what is reported is the step asked for" "$body" '*enable = task->single_step;'

# The frame a signal handler saves loses the trap flag of a step; the handler
# starts without the program's own one.
body=$(cfunc "$T" hal_task_signal_enter)
ordered "a signal entry drops the step from the saved frame after saving it" "$body" \
    'running_task->signal_frame[depth] = *frame;' \
    'task_copy_step_flags(&running_task->signal_frame[depth], running_task);'
ordered "a signal entry clears the program's flag after saving it" "$body" \
    'task_copy_step_flags(&running_task->signal_frame[depth], running_task);' \
    'i386_task_set_program_trap(running_task, frame, 0);'
if [ "$(first "$body" 'task_copy_step_flags(frame')" -eq 0 ]; then
	ok "a signal entry leaves the live frame's step"
else
	bad "a signal entry leaves the live frame's step"
fi

# A signal return records the restored program's flag again.
body=$(cfunc "$T" hal_task_signal_return)
ordered "a signal return records the flag of the restored frame" "$body" \
    '*frame = running_task->signal_frame[depth];' \
    'i386_task_set_program_trap(running_task, frame, (frame->eflags & EFLAGS_TF) != 0U);'

# A forked child starts without the parent's step.
body=$(cfunc "$T" hal_task_fork_current)
has "a fork drops the step from the child's flags" "$body" \
    'resume->initial.user.eflags = i386_task_program_flags(running_task, source->eflags);'
has "a forked child has no step asked of it" "$body" 'child->single_step = 0;'
has "a forked child has no recorded program flag" "$body" 'child->program_trap = 0;'

# An exec forgets both marks, whose trap flag the rebuilt frame no longer has.
body=$(cfunc "$T" hal_task_exec_current)
ordered "an exec forgets the step" "$body" 'frame->eflags = EFLAGS_IF' 'running_task->single_step = 0;'
ordered "an exec forgets the program's flag" "$body" 'frame->eflags = EFLAGS_IF' 'running_task->program_trap = 0;'

# Nothing else writes the step mark: the two branches of a step request, a fork and an exec.
writes=$( { nocomments "$T"; nocomments "$D"; } | grep -Ec '(->|[.])single_step[[:space:]]*=[^=]')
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
