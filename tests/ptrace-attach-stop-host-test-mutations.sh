#!/bin/sh
# Mutation check of tests/ptrace-attach-stop-host-test.c.
#
#   sh tests/ptrace-attach-stop-host-test-mutations.sh [WORKDIR]
#
# It covers how a stop for a signal is begun: what forbids it, what counts a
# SIGCONT, when the group is judged, and which stops a late SIGCONT leaves.
# It also covers two stops that meet: how the one under way is ended before the
# next is recorded, and how each thread gets its own answer from the tracer.
# Each mutation changes one thing in a copy of src/kern/proc/process.c or
# src/kern/proc/signal.c; the test, built against the copy, must FAIL (its log
# holds a "FAIL" line; a build that fails does not count as killed).  Prints
# `pmN: KILLED` or `pmN: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived, did not apply, or did not build.  The unmutated
# sources must PASS first.  The tree's sources are not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
PROCESS=$ROOT/src/kern/proc/process.c
SIGNAL=$ROOT/src/kern/proc/signal.c
WORK=${1:-${TMPDIR:-build/tmp}/ptrace-attach-stop-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME PROCESS SIGNAL: builds the test against the two sources and
# runs it.  Returns 0 if it passes, 1 if it fails, 2 if it does not build.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DKERN_PROCESS_TEST -DHAL_ARCH_X86_64 -I"$ROOT/src/kern/proc" \
		-DPTRACE_ATTACH_STOP_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" -no-pie \
		-Wl,--unresolved-symbols=ignore-all \
		"$ROOT/tests/ptrace-attach-stop-host-test.c" "$3" -o "$WORK/$1" \
		>"$WORK/$1.log" 2>&1 || return 2
	timeout 60 "$WORK/$1" >>"$WORK/$1.log" 2>&1 && return 0
	return 1
}

# mutate ID FILE OLD NEW [OLD NEW ...]: replaces the first OLD (an exact
# string) of each pair with its NEW in a copy of FILE (process or signal) and
# runs the test.
mutate() {
	id=$1
	file=$2
	shift 2
	n=$((n + 1))
	if [ "$file" = process ]; then
		source=$PROCESS
		process_copy=$WORK/$id.c
		signal_copy=$SIGNAL
	else
		source=$SIGNAL
		process_copy=$PROCESS
		signal_copy=$WORK/$id.c
	fi
	if ! SRC=$source OUT=$WORK/$id.c /usr/bin/python3 -I -c '
import os, sys
s = open(os.environ["SRC"]).read()
pairs = sys.argv[1:]
for old, new in zip(pairs[0::2], pairs[1::2]):
    if old not in s:
        raise SystemExit(1)
    s = s.replace(old, new, 1)
open(os.environ["OUT"], "w").write(s)
' "$@"; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	build_run "$id" "$process_copy" "$signal_copy"
	case $? in
	0)
		echo "$id: SURVIVED"
		survived=$((survived + 1))
		;;
	1)
		if grep -q '^FAIL ' "$WORK/$id.log"; then
			echo "$id: KILLED ($(grep -m1 '^FAIL ' "$WORK/$id.log"))"
		else
			echo "$id: FAILED WITHOUT A CHECK"
			survived=$((survived + 1))
		fi
		;;
	*)
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		;;
	esac
}

build_run base "$PROCESS" "$SIGNAL" ||
	{ echo "unmutated sources fail"; cat "$WORK/base.log"; exit 1; }

# pm1: the SIGSTOP of an attach is judged as any other stop signal.
mutate pm1 process '	} else if (curthread->trace_attach_taken) {' '	} else if (0 && curthread->trace_attach_taken) {'
# pm2: a stop in a call for a traced process skips the tracer report.
mutate pm2 signal '	/* A process nobody traces stops without a report. */
	if (!process->traced) {' '	/* A process nobody traces stops without a report. */
	if (1) {'
# pm3: a SIGCONT that came after the signal was taken is not looked at.
mutate pm3 process '	} else if (process->continue_sequence != continue_sequence) {' '	} else if (0 && process->continue_sequence != continue_sequence) {'
# pm4: an orphaned group is stopped.
mutate pm4 process '	} else if (signo != SIGSTOP &&' '	} else if (0 && signo != SIGSTOP &&'
# pm5: SIGSTOP is dropped like the stop signals of a terminal.
mutate pm5 process '	} else if (signo != SIGSTOP &&
	    (process->flags' '	} else if ((process->flags'
# pm6: a SIGCONT sent to the process is not counted.
mutate pm6 signal '		 * begins no stop.
		 */
		process->continue_sequence++;' '		 * begins no stop.
		 */'
# pm7: a SIGCONT sent to a thread is not counted.
mutate pm7 signal '		/* Counts it, as a process-directed SIGCONT is counted. */
		process->continue_sequence++;' ''
# pm8: the group is judged before the tree lock is taken.
mutate pm8 process '	int kill_pending;
	int start;' '	int kill_pending;
	int orphaned;
	int start;' '	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	kill_pending = signal_kill_pending_locked(curthread);' '	orphaned = process_pgrp_is_orphaned(process);
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	kill_pending = signal_kill_pending_locked(curthread);' '	    (process->flags & PROCESS_PGRP_ORPHANED) != 0) {' '	    orphaned != 0) {'
# pm9: a thread that begins no stop does not join the one under way.
mutate pm9 process '	/* Joins the stop, whoever began it; a kill ends it here. */
	process_stop_current(0);' '	/* Joins the stop, whoever began it; a kill ends it here. */
	if (start)
		process_stop_current(0);'

# pm10: a late SIGCONT ends a newer stop.
mutate pm10 process '	if (!report_continued ||
	    process->stop_continue_sequence != process->continue_sequence)' '	if (1)'
# pm11: a stop is taken to be older than the last SIGCONT before it.
mutate pm11 process '	process->stop_continue_sequence = continue_sequence;
	process->stop_target_count = 0;' '	process->stop_continue_sequence = continue_sequence - 1U;
	process->stop_target_count = 0;' '	if (start && process->continue_sequence == continue_sequence)' '	if (0)'
# pm12: a stop joined for a newer signal stays as old as it was.
mutate pm12 process '	if (start && process->continue_sequence == continue_sequence)' '	if (0)'
# pm13: a stop for a tracer is taken to be older than the SIGCONT it shows.
mutate pm13 process '		process_stop_begin_locked(process, signo,
		    process->continue_sequence);' '		process_stop_begin_locked(process, signo,
		    process->continue_sequence - 1U);'
# pm14: a stop signal that is dropped makes an older stop as new as itself.
mutate pm14 process '	if (start && process->continue_sequence == continue_sequence)' '	if (process->continue_sequence == continue_sequence)'
# pm15: joining an open stop clears the attach mark before the signal is offered.
mutate pm15 process '	if (signo != 0 && curthread->trace_attach_taken) {' '	if (curthread->trace_attach_taken) {'
# pm16: a stop signal passed on by the tracer ignores a SIGCONT during the report.
mutate pm16 signal '		process_stop_for_signal(delivered, continue_sequence);' '		process_stop_for_signal(delivered, process->continue_sequence);'

# pm17: the stop under way is waited for once; a further one is recorded over.
mutate pm17 process '	for (;;) {
		/*
		 * A step' '	taken_back = -1;
	for (;;) {
		/*
		 * A step' '		if (!process->stop_requested)
			break;

		/* Joins' '		if (!process->stop_requested || taken_back >= 0)
			break;

		/* Joins'
# pm18: the tracer is not looked for again after the wait.
mutate pm18 process '	for (;;) {
		/*
		 * A step' '	taken_back = -1;
	for (;;) {
		/*
		 * A step' '		if (!process->traced) {
			spin_unlock_irqrestore' '		if (!process->traced && taken_back < 0) {
			spin_unlock_irqrestore'
# pm19: a kill that came during the wait is not looked for.
mutate pm19 process '		if (kill_pending || thread->terminate_requested) {' '		(void)kill_pending;
		if (thread->terminate_requested) {'
# pm20: a retirement that came during the wait is not looked for.
mutate pm20 process '		if (kill_pending || thread->terminate_requested) {' '		if (kill_pending) {'
# pm21: what was taken back during the wait is forgotten.
mutate pm21 process '		if (taken_back != 0)
			withdrawn = 1;' '		if (taken_back != 0 && 0)
			withdrawn = 1;'
# pm22: the end of a stop does not give the answer to its thread.
mutate pm22 process '		if (process->trace_stopped)
			process_trace_answer_locked(process);' '		if (0)
			process_trace_answer_locked(process);'
# pm23: a signal given after a SIGCONT ended the stop is not passed on.
mutate pm23 process '	if (process->trace_requests == 0 &&
	    process->traced &&' '	if (0 && process->trace_requests == 0 &&
	    process->traced &&'
# pm24: it is passed on also when the tracer has let go.
mutate pm24 process '	    process->traced &&
	    !process->trace_stopped &&' '	    !process->trace_stopped &&'
# pm25: a later signal takes the place of an answer already given.
mutate pm25 process '		if (process->trace_signal >= 0 && thread->trace_answer < 0)' '		if (process->trace_signal >= 0)'
# pm26: a record left without a continue is not put away.
mutate pm26 process '	if (process->trace_stopped && process->trace_thread == thread->tid) {' '	if (0) {'
# pm27: a record is not marked as waiting for its answer.
mutate pm27 process '	thread->trace_answer = -1;' '	thread->trace_answer = 0;'
# sm1: a full queue refuses a signal that is dropped and needs no entry.
mutate sm1 signal '	if (!dropped && queued_notification &&' '	if (queued_notification &&'
# sm2: a full queue refuses a signal only after a SIGCONT was counted.
mutate sm2 signal '	/* Refuses a signal that finds the queue full, before it has any effect. */' '	if (signo == SIGCONT)
		process->continue_sequence++;'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
