#!/bin/sh
# Mutation check of tests/wait-cancel-syscall-host-test.c.
#
#   sh tests/wait-cancel-syscall-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/syscall.c; the test,
# built against the copy, must FAIL.  Prints `wmN: KILLED` or `wmN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived
# or did not apply.  The unmutated source must PASS first.  The tree's source
# is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/syscall.c
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/wait-cancel-syscall-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
		-DWAIT_CANCEL_SYSCALL_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" -no-pie \
		-Wl,--unresolved-symbols=ignore-all \
		"$ROOT/tests/wait-cancel-syscall-host-test.c" -o "$WORK/$1" \
		>"$WORK/$1.log" 2>&1 || return 2
	timeout 60 "$WORK/$1" >>"$WORK/$1.log" 2>&1 && return 0
	return 1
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

# wm1: a sigreturn may run again.
mutate wm1 '	if (number == KERN_SYS_sigreturn)
		return 1;' '	if (number == KERN_SYS_sigreturn)
		return 0;'
# wm2: a close may run again.
mutate wm2 '	if (number == KERN_SYS_close)
		return 1;' '	if (number == KERN_SYS_close)
		return 0;'
# wm3: a call that runs once still runs again after a stop of another thread.
mutate wm3 '		if (syscall_runs_once(dispatch_number))
			break;' '		if (syscall_runs_once(dispatch_number) &&
		    !thread->stop_interrupted)
			break;'

# wm4: a call told of a signal that is gone does not run again.
mutate wm4 '			    thread->signal_interrupted) {' '			    0) {'
# wm5: a run keeps what the run before it was told.
mutate wm5 '			thread->signal_interrupted = 0;
' ''
# wm6: a redispatched nanosleep computes its deadline again.
mutate wm6 '	error = syscall_restart_deadline_after(ticks, &deadline);
	if (error != 0)
		return -error;

	/* Sleeps until the deadline, a signal' '	error = syscall_restart_deadline_rearm(ticks, &deadline);
	if (error != 0)
		return -error;

	/* Sleeps until the deadline, a signal'
# wm7: nanosleep ends unless a stop was all that woke it.
mutate wm7 '		/* Sleeps on unless a signal is this thread'"'"'s to take. */
		if (signal_stop_before_return(curthread) !=
		    SIGNAL_STOP_RETURN_INTERRUPT) {' '		/* Sleeps on unless a signal is this thread'"'"'s to take. */
		if (signal_stop_before_return(curthread) ==
		    SIGNAL_STOP_RETURN_REDISPATCH) {'
# wm8: nanosleep does not note that it was told of a signal.
mutate wm8 '		curthread->signal_interrupted = 1;

		/* Sleeps on' '
		/* Sleeps on'
# wm9: sigsuspend ends unless a stop was all that woke it.
mutate wm9 '			/* Waits on for a stop, or for a signal that has gone. */
			if (signal_stop_before_return(curthread) !=
			    SIGNAL_STOP_RETURN_INTERRUPT) {' '			/* Waits on for a stop, or for a signal that has gone. */
			if (signal_stop_before_return(curthread) ==
			    SIGNAL_STOP_RETURN_REDISPATCH) {'
# wm10: sigsuspend does not note that it was told of a signal.
mutate wm10 '			curthread->signal_interrupted = 1;

			/* Waits on' '
			/* Waits on'
# wm11: a sigreturn killed while it waited for memory returns to user mode.
mutate wm11 '	if (fatal == SIGNAL_FATAL_KILL)
		exit1_signal(SIGKILL);
' ''
# wm12: a system call starts with what the one before it slept for memory.
mutate wm12 '		thread->vm_shortage_slept = 0;
' '		thread->vm_shortage_slept += 0;
'
# wm13: a call restarted after its handler keeps what the sigreturn slept.
mutate wm13 '			thread->vm_shortage_slept = 0;
			continue;' '			continue;'
# wm14: a call run again after the stop of another thread starts afresh.
mutate wm14 '			if (result == -EINTR) {
				syscall_restart_prepare_stop(thread);' '			if (result == -EINTR) {
				thread->vm_shortage_slept = 0;
				syscall_restart_prepare_stop(thread);'
# wm15: a call run again after its own stop starts afresh.
mutate wm15 '			    thread->signal_interrupted) {
				syscall_restart_prepare_stop(thread);' '			    thread->signal_interrupted) {
				thread->vm_shortage_slept = 0;
				syscall_restart_prepare_stop(thread);'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
