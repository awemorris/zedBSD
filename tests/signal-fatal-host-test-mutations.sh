#!/bin/sh
# Mutation check of tests/signal-fatal-host-test.c.  Every copy is built and
# checked by tests/signal-fatal-host-test.sh, so the same check of the object
# guards each run.
#
#   sh tests/signal-fatal-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/signal.c; the
# test, built against the copy, must FAIL.  Prints `mN: KILLED` or `mN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived
# or did not apply.  The unmutated source must PASS first.  The tree's source
# is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/signal.c
WORK=${1:-${TMPDIR:-build/tmp}/signal-fatal-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.
build_run() {
	SIGNAL_FATAL_TEST_SOURCE=$2 sh "$ROOT/tests/signal-fatal-host-test.sh" \
		"$WORK/$1.work" >"$WORK/$1.log" 2>&1
}

# mutate ID OLD NEW: replaces the first OLD (an exact string) with NEW in a
# copy and runs the test.
mutate() {
	id=$1
	n=$((n + 1))
	if ! OLD=$2 NEW=$3 SRC=$SRC OUT=$WORK/$id.c /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"], 1))
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if build_run "$id" "$WORK/$id.c"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL [^(]*:[0-9]*: ' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -m1 '^FAIL [^(]*:[0-9]*: ' "$WORK/$id.log"))"
	else
		echo "$id: FAILED WITHOUT A CHECK"
		survived=$((survived + 1))
	fi
}

build_run base "$SRC" || { echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

# m1: the process's pending set is not looked at.
mutate m1 '	if (((thread->signal_pending | process->signal_pending) &' \
	'	if (((thread->signal_pending | (process->signal_pending & 0)) &'
# m2: a retirement is looked at before a kill.
mutate m2 '	if (signal_kill_pending_locked(thread) ||' \
	'	if (thread->terminate_requested)
		fatal = SIGNAL_FATAL_RETIRE;
	else if (signal_kill_pending_locked(thread) ||'
# m3: an exiting process is not looked at.
mutate m3 'process->state == PROCESS_EXITING)
		fatal = SIGNAL_FATAL_KILL;' '0)
		fatal = SIGNAL_FATAL_KILL;'

# m4: a signal another thread's sigtimedwait() claims still counts.
mutate m4 '(process->signal_pending & ~signal_wait_claims_locked(process))) &' \
	'(process->signal_pending)) &'
# m5: the signal mask does not hide a signal.
mutate m5 '	    ~thread->signal_mask;
	pending |=' '	    ~0UL;
	pending |='
# m6: an ignored signal counts.
mutate m6 '		if (action->handler == (uintptr_t)SIG_IGN ||
		    (action->handler == (uintptr_t)SIG_DFL &&
		     signal_ignored_default(signo)))
			continue;
		return 1;' '		if (action->handler == (uintptr_t)SIG_IGN)
			continue;
		return 1;'
# m7: a signal the default action ignores counts.
mutate m7 '		    (action->handler == (uintptr_t)SIG_DFL &&
		     signal_ignored_default(signo)))
			continue;
		return 1;' '		    0)
			continue;
		return 1;'

# m8: a question about another thread notes the signal on this one.
mutate m8 '	if (pending != 0 && thread == curthread)' '	if (pending != 0)'
# m9: a question that finds nothing notes a signal all the same.
mutate m9 '	if (pending != 0 && thread == curthread)' '	if (thread == curthread)'
# m10: the thread that is told of a signal does not note it.
mutate m10 '		curthread->signal_interrupted = 1;
' '		curthread->signal_interrupted = 0;
'
# m11: init's stack is read after all.
mutate m11 'if (process->pid == 1)
		return;

	/* The words' 'if (0)
		return;

	/* The words'
# m12: the stack of every process but init is skipped.
mutate m12 'if (process->pid == 1)
		return;

	/* The words' 'if (process->pid != 1)
		return;

	/* The words'
# m13: a copy that ran short is judged a second time, and another thread that
# takes the kill in between leaves the frame's failure to end the process.
mutate m13 '	if (fatal == SIGNAL_FATAL_KILL)
		exit1_signal(SIGKILL);
	if (fatal == SIGNAL_FATAL_RETIRE)' '	if (copy_error == ENOMEM)
		fatal = signal_fatal_pending(thread);
	if (fatal == SIGNAL_FATAL_KILL)
		exit1_signal(SIGKILL);
	if (fatal == SIGNAL_FATAL_RETIRE)'
# m14: a copy made again keeps what the try before it slept, and is refused
# again at each wake.
mutate m14 '	curthread->vm_shortage_slept = 0;

	/* Succeeded: the copy is worth' '	/* Succeeded: the copy is worth'
# m15: the copy of the frame starts with what the system call had slept.
mutate m15 '	thread->vm_shortage_slept = 0;
	do {
		copy_error' '	do {
		copy_error'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
