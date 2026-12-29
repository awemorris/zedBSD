#!/bin/sh
# Mutation check of tests/process-stop-kill-host-test.c.
#
#   sh tests/process-stop-kill-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/process.c; the
# test, built against the copy, must FAIL (its log holds a "FAIL" line; a
# build that fails does not count as killed).  Prints `pmN: KILLED` or `pmN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived,
# did not apply, or did not build.  The unmutated source must PASS first.  The
# tree's source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/process.c
WORK=${1:-${TMPDIR:-build/tmp}/process-stop-kill-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.  Returns
# 0 if it passes, 1 if it fails, 2 if it does not build.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DKERN_TEST_CHECKPOINTS -DKERN_PROCESS_TEST -I"$ROOT/src/kern/proc" \
		-DPROCESS_STOP_KILL_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/process-stop-kill-host-test.c" -o "$WORK/$1" \
		>"$WORK/$1.log" 2>&1 || return 2
	timeout 60 "$WORK/$1" >>"$WORK/$1.log" 2>&1 && return 0
	return 1
}

# mutate ID OLD NEW [OLD2 NEW2]: replaces the first OLD (an exact string)
# with NEW, and then OLD2 with NEW2, in a copy and runs the test.
mutate() {
	id=$1
	n=$((n + 1))
	if ! OLD=$2 NEW=$3 OLD2=${4-} NEW2=${5-} SRC=$SRC OUT=$WORK/$id.c /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
s = s.replace(os.environ["OLD"], os.environ["NEW"], 1)
if os.environ["OLD2"]:
    if os.environ["OLD2"] not in s:
        raise SystemExit(1)
    s = s.replace(os.environ["OLD2"], os.environ["NEW2"], 1)
open(os.environ["OUT"], "w").write(s)
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	build_run "$id" "$WORK/$id.c"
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

build_run base "$SRC" || { echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

# pm1: the check at the entry is removed.
mutate pm1 '	if (signal_kill_pending_locked(curthread)) {
		(void)process_continue_locked(process, 0);
		return 0;
	}' '	if (0) {
		(void)process_continue_locked(process, 0);
		return 0;
	}'
# pm2: the check in the loop is removed.
mutate pm2 '		if (signal_kill_pending_locked(curthread)) {
			(void)process_continue_locked(process, 0);
			break;
		}' '		if (0) {
			(void)process_continue_locked(process, 0);
			break;
		}'
# pm3: the check at the entry no longer cancels the stop.
mutate pm3 '		(void)process_continue_locked(process, 0);
		return 0;' '		return 0;'
# pm4: the thread acknowledges once, before the loop, as it did.
mutate pm4 '	while (process->stop_requested) {
		/* A kill seen after a wake ends the stop. */' '	if (curthread->stop_generation != process->stop_generation) {
		curthread->stop_generation = process->stop_generation;
		process->stop_ack_count++;
	}

	while (process->stop_requested) {
		/* A kill seen after a wake ends the stop. */' '		if (curthread->stop_generation != process->stop_generation) {
			curthread->stop_generation = process->stop_generation;

			/*
			 * A tracer that let go may still have settings on this
			 * thread.  They are taken back before the thread
			 * counts: the stop is published only when every thread
			 * has, so none of the next tracer'"'"'s settings is taken.
			 */
			withdrawn = process_trace_withdraw_current_locked();
			if (withdrawn != 0)
				taken_back = 1;
			process->stop_ack_count++;
		}

		if (process->state == PROCESS_RUNNING &&' '		if (process->state == PROCESS_RUNNING &&'
# pm5: the cancel does not wake the sleeping threads.
mutate pm5 '			if (thread->state == THREAD_SLEEPING)
				sched_wakeup(thread);' '			if (thread->state == THREAD_SLEEPING)
				(void)thread;'
# rm1: a thread that exec retires does not leave the stop.
mutate rm1 '		if (curthread->terminate_requested)
			break;
' ''
# rm2: the retire check comes before the kill check.
mutate rm2 '		if (signal_kill_pending_locked(curthread)) {
			(void)process_continue_locked(process, 0);
			break;
		}

		/*
		 * A thread that exec retires leaves the stop without ending
		 * it: the stop stays for the threads that remain, and the
		 * thread that execs takes it on its way back to user mode.
		 */
		if (curthread->terminate_requested)
			break;
' '		if (curthread->terminate_requested)
			break;

		if (signal_kill_pending_locked(curthread)) {
			(void)process_continue_locked(process, 0);
			break;
		}
'
# rm3: the retired thread ends the stop as it leaves.
mutate rm3 '		if (curthread->terminate_requested)
			break;' '		if (curthread->terminate_requested) {
			(void)process_continue_locked(process, 0);
			break;
		}'
# rm4: a thread's exit does not wake the acknowledged sleepers.
mutate rm4 '		if (member != thread &&
		    member->state == THREAD_SLEEPING &&
		    member->stop_generation == process->stop_generation)
			sched_wakeup(member);' '		if (member != thread &&
		    member->state == THREAD_SLEEPING &&
		    member->stop_generation == process->stop_generation)
			(void)member;'

# tr1: a stop no trace stop took leaves no record for the tracer.
mutate tr1 '			if (process->traced && !process->trace_stopped) {' '			if (0 && process->traced && !process->trace_stopped) {'
# tr2: the record is written over the one a joined trace stop wrote.
mutate tr2 '			if (process->traced && !process->trace_stopped) {' '			if (process->traced) {'
# tr3: the record is written for a process nobody traces too.
mutate tr3 '			if (process->traced && !process->trace_stopped) {' '			if (!process->trace_stopped) {'
# tr4: the record names no thread.
mutate tr4 '				process->trace_thread = curthread->tid;
				process->trace_stop_kind = PTRACE_STOP_SIGNAL;' '				process->trace_stop_kind = PTRACE_STOP_SIGNAL;'
# tr5: the record names the wrong kind of stop.
mutate tr5 '				process->trace_stop_kind = PTRACE_STOP_SIGNAL;
				process->trace_signal = -1;' '				process->trace_signal = -1;'
# tr6: the record leaves the signal the tracer last chose in place.
mutate tr6 '				process->trace_signal = -1;
				kern_memset(&process->trace_siginfo, 0,' '				kern_memset(&process->trace_siginfo, 0,'
# tr7: the record leaves the description of the earlier stop in place.
mutate tr7 '				kern_memset(&process->trace_siginfo, 0,
				    sizeof(process->trace_siginfo));
				process->trace_siginfo.si_signo =' '				process->trace_siginfo.si_signo ='
# tr8: the record carries no stop signal.
mutate tr8 '				process->trace_siginfo.si_signo =
				    process->stop_signo;' '				process->trace_siginfo.si_signo = 0;'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
