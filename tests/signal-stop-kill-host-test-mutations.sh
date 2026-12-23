#!/bin/sh
# Mutation check of tests/signal-stop-kill-host-test.c.
#
#   sh tests/signal-stop-kill-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/signal.c; the
# test, built against the copy, must FAIL.  Prints `smN: KILLED` or `smN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived
# or did not apply.  The unmutated source must PASS first.  The tree's source
# is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/signal.c
WORK=${1:-${TMPDIR:-/tmp}/signal-stop-kill-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DKERN_TEST_CHECKPOINTS -DHAL_ARCH_X86_64 \
		-DSIGNAL_STOP_KILL_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/signal-stop-kill-host-test.c" -o "$WORK/$1" \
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

# sm1: the check before the stop is removed.
mutate sm1 '	if (signal_kill_pending_locked(thread)) {
		spin_unlock_irqrestore(&process->lock, irq);
		return SIGNAL_STOP_RETURN_INTERRUPT;
	}' '	if (0) {
		spin_unlock_irqrestore(&process->lock, irq);
		return SIGNAL_STOP_RETURN_INTERRUPT;
	}'
# sm2: the check after the stop is removed.
mutate sm2 '	if (signal_fatal_pending(thread) != SIGNAL_FATAL_NONE)
		return SIGNAL_STOP_RETURN_INTERRUPT;' '	if (0)
		return SIGNAL_STOP_RETURN_INTERRUPT;'
# sm3: the check after the stop ignores a retirement.
mutate sm3 '	if (signal_fatal_pending(thread) != SIGNAL_FATAL_NONE)
		return SIGNAL_STOP_RETURN_INTERRUPT;' '	if (signal_kill_pending(thread))
		return SIGNAL_STOP_RETURN_INTERRUPT;'
# dm1: a thread that exec retires takes any signal, not only a kill.
mutate dm1 '	if (thread->terminate_requested &&
	    !signal_kill_pending_locked(thread)) {' '	if (0) {'
# dm2: a thread that exec retires does not let a kill through.
mutate dm2 '	if (thread->terminate_requested &&
	    !signal_kill_pending_locked(thread)) {' '	if (thread->terminate_requested) {'
# om1: a stop at the end of a call is taken in an orphaned group too.
mutate om1 '	if (!dropped)
		process_stop_current(signo);' '	process_stop_current(signo);
	(void)dropped;'
# om2: a stop on the way to user mode is taken in an orphaned group too.
mutate om2 '			if (dropped)
				goto retry;' '			(void)dropped;'
# om3: SIGSTOP is dropped like the stop signals of a terminal.
mutate om3 '	if (signo == SIGSTOP)
		return 0;

	/* Reports whether' '	if (signo == 0)
		return 0;

	/* Reports whether'
# om4: the stop a tracer waits for is dropped.
mutate om4 '	if (!process->traced)
		dropped =' '	if (1)
		dropped ='
# om5: every group counts as orphaned.
mutate om5 '	return orphaned;' '	return orphaned || 1;'
# om6: the group is looked at with the process lock held.
mutate om6 '			dropped = signal_stop_dropped(process, signo);' '			irq = spin_lock_irqsave(&process->lock);
			dropped = signal_stop_dropped(process, signo);
			spin_unlock_irqrestore(&process->lock, irq);'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
