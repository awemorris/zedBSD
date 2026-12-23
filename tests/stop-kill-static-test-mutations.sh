#!/bin/sh
# Mutation check of tests/stop-kill-static-test.sh.
#
#   sh tests/stop-kill-static-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of one of the files the static
# test reads (syscall.c, tty.c, process.c, signal.c, exec.c, ptrace.c); the
# copies are laid out under WORKDIR as a small tree, and the static test, run
# on that tree, must FAIL (its log holds a "FAIL:" line).  Prints `skN: KILLED` or
# `skN: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived or did not apply.  The unmutated tree must PASS first.  The tree's
# source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TEST=$ROOT/tests/stop-kill-static-test.sh
WORK=${1:-${TMPDIR:-build/tmp}/stop-kill-static-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# The files of the tree the test reads, relative to the root.
FILES="src/kern/syscall.c src/kern/tty/tty.c src/kern/proc/process.c src/kern/proc/signal.c \
	src/kern/exec/exec.c src/kern/proc/ptrace.c"

# make_tree DIR: copies the files the test reads into a tree under DIR.
make_tree() {
	for file in $FILES; do
		mkdir -p "$1/$(dirname "$file")"
		cp "$ROOT/$file" "$1/$file"
	done
}

# mutate ID FILE OLD NEW: replaces the first OLD (an exact string) in the copy
# of FILE (relative to the root) with NEW and runs the static test on the tree.
mutate() {
	id=$1
	n=$((n + 1))
	make_tree "$WORK/$id"
	if ! OLD=$3 NEW=$4 TARGET=$WORK/$id/$2 /usr/bin/python3 -I -c '
import os
s = open(os.environ["TARGET"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
open(os.environ["TARGET"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"], 1))
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if sh "$TEST" "$WORK/$id" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL: ' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -m1 '^FAIL: ' "$WORK/$id.log"))"
	else
		echo "$id: FAILED WITHOUT A CHECK"
		survived=$((survived + 1))
	fi
}

make_tree "$WORK/base"
sh "$TEST" "$WORK/base" >"$WORK/base.log" 2>&1 ||
	{ echo "unmutated tree fails"; cat "$WORK/base.log"; exit 1; }

# sk1: process_stop_current does not leave the loop for a retired thread.
mutate sk1 src/kern/proc/process.c '		if (curthread->terminate_requested)
			break;
' ''
# sk2: the retire check of process_stop_current comes before the kill check.
mutate sk2 src/kern/proc/process.c '		if (signal_kill_pending_locked(curthread)) {
			(void)process_continue_locked(process, 0);
			break;
		}

		/*
		 * A thread that exec retires' '		if (curthread->terminate_requested)
			break;

		if (signal_kill_pending_locked(curthread)) {
			(void)process_continue_locked(process, 0);
			break;
		}

		/*
		 * A thread that exec retires' '		if (curthread->terminate_requested)
			break;

		/*
		 * Acknowledges' '		/*
		 * Acknowledges'
# sk3: the guard of signal_deliver_on_user_return is removed.
mutate sk3 src/kern/proc/signal.c '	if (thread->terminate_requested &&
	    !signal_kill_pending_locked(thread)) {
		spin_unlock_irqrestore(&process->lock, irq);
		return;
	}
' ''
# sk4: the guard of signal_deliver_on_user_return stops a kill too.
mutate sk4 src/kern/proc/signal.c '	    !signal_kill_pending_locked(thread)) {
		spin_unlock_irqrestore(&process->lock, irq);
		return;' '	    1) {
		spin_unlock_irqrestore(&process->lock, irq);
		return;'
# sk5: the guard comes after the gathering of the pending signals.
mutate sk5 src/kern/proc/signal.c '	if (thread->terminate_requested &&
	    !signal_kill_pending_locked(thread)) {
		spin_unlock_irqrestore(&process->lock, irq);
		return;
	}

	pending = (thread->signal_pending |
	    (process->signal_pending & ~signal_wait_claims_locked(process))) &
	    ~thread->signal_mask;' '	pending = (thread->signal_pending |
	    (process->signal_pending & ~signal_wait_claims_locked(process))) &
	    ~thread->signal_mask;
	if (thread->terminate_requested &&
	    !signal_kill_pending_locked(thread)) {
		spin_unlock_irqrestore(&process->lock, irq);
		return;
	}'
# sk6: kernel_user_return_handler does not exit a thread retired in the delivery.
mutate sk6 src/kern/proc/signal.c '	/* A thread retired while it delivered exits rather than return. */
	if (curthread != NULL && curthread->terminate_requested)
		thread_exit(0);

' ''
# sk7: the exit of kernel_user_return_handler comes after the IRQs are closed.
mutate sk7 src/kern/proc/signal.c '	/* A thread retired while it delivered exits rather than return. */
	if (curthread != NULL && curthread->terminate_requested)
		thread_exit(0);

	/* Closes the window again. */
	if (!hal_irq_disable())
		HAL_FATAL("user-return callback returned with IRQs disabled");' '	/* Closes the window again. */
	if (!hal_irq_disable())
		HAL_FATAL("user-return callback returned with IRQs disabled");
	if (curthread != NULL && curthread->terminate_requested)
		thread_exit(0);'

# sk8: the exec stop is not preceded by the end of an open stop.
mutate sk8 src/kern/exec/exec.c '		if (process_stop_requested(curthread))
			process_stop_current(0);
' ''
# sk9: the open stop is finished after the exec stop begins.
mutate sk9 src/kern/exec/exec.c '		if (process_stop_requested(curthread))
			process_stop_current(0);
		(void)process_trace_stop(PTRACE_STOP_EXEC, SIGTRAP, NULL);' '		(void)process_trace_stop(PTRACE_STOP_EXEC, SIGTRAP, NULL);
		if (process_stop_requested(curthread))
			process_stop_current(0);'
# sk10: the open stop is finished whether or not one is requested.
mutate sk10 src/kern/exec/exec.c '		if (process_stop_requested(curthread))
			process_stop_current(0);' '		process_stop_current(0);'
# sk11: the open stop is finished for an untraced process too.
mutate sk11 src/kern/exec/exec.c '	if (process->traced) {
		/*
		 * A stop that was under way' '	if (process_stop_requested(curthread))
		process_stop_current(0);
	if (process->traced) {
		/*
		 * A stop that was under way' '		if (process_stop_requested(curthread))
			process_stop_current(0);
		(void)process_trace_stop' '		(void)process_trace_stop'
# sk12: trace_thread has no fallback to a live thread.
mutate sk12 src/kern/proc/ptrace.c '	if (found == NULL && requested == 0) {' '	if (0) {'
# sk13: the trace record of a stop no trace stop joined is not written.
mutate sk13 src/kern/proc/process.c '			if (process->traced && !process->trace_stopped) {' '			if (0) {'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
