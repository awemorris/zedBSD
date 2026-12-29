#!/bin/sh
# Mutation check of tests/tty-background-signal-static-test.sh.
#
#   sh tests/tty-background-signal-static-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/tty/tty.c; the static
# test, run on the copy, must FAIL (its log holds a "FAIL:" line).  Prints
# `tmN: KILLED` or `tmN: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.  The unmutated source must PASS
# first.  The tree's source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/tty/tty.c
TEST=$ROOT/tests/tty-background-signal-static-test.sh
WORK=${1:-${TMPDIR:-build/tmp}/tty-background-signal-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# mutate ID OLD NEW [OLD2 NEW2]: replaces the first OLD (an exact string)
# with NEW, and then OLD2 with NEW2, in a copy and runs the static test on it.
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
	if sh "$TEST" "$ROOT" "$WORK/$id.c" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL: ' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -m1 '^FAIL: ' "$WORK/$id.log"))"
	else
		echo "$id: FAILED WITHOUT A CHECK"
		survived=$((survived + 1))
	fi
}

sh "$TEST" "$ROOT" "$SRC" >"$WORK/base.log" 2>&1 ||
	{ echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

# tm1: the check before the stop is removed.
mutate tm1 '		/* A signal already deliverable is taken before the group is stopped. */
		if (signal_pending_unblocked(thread_current()))
			return EINTR;
' ''
# tm2: the check after the stop is removed.
mutate tm2 '		if (signal_pending_unblocked(thread_current()))
			return EINTR;

		/* SIGCONT does not necessarily foreground the group. */' '		/* SIGCONT does not necessarily foreground the group. */'
# tm3: the check after the stop comes before the stop.
mutate tm3 '		job_stop = signal_job_stop_current(thread_current(), signo,
		    &stop_info, sequence);
' '		if (signal_pending_unblocked(thread_current()))
			return EINTR;
		job_stop = signal_job_stop_current(thread_current(), signo,
		    &stop_info, sequence);
' '		if (signal_pending_unblocked(thread_current()))
			return EINTR;

		/* SIGCONT does not necessarily foreground the group. */' '		/* SIGCONT does not necessarily foreground the group. */'
# tm4: the check before the stop comes after the signal to the group.
mutate tm4 '		if (signal_pending_unblocked(thread_current()))
			return EINTR;

		/*
		 * The default action consumes' '		/*
		 * The default action consumes' '		job_stop = signal_job_stop_current(thread_current(), signo,
		    &stop_info, sequence);
' '		if (signal_pending_unblocked(thread_current()))
			return EINTR;
		job_stop = signal_job_stop_current(thread_current(), signo,
		    &stop_info, sequence);
'
# tm5: the check after the stop no longer ends the call.
mutate tm5 '		 * handler and stops anew if the group is still in the background.
		 */
		if (signal_pending_unblocked(thread_current()))
			return EINTR;' '		 * handler and stops anew if the group is still in the background.
		 */
		if (signal_pending_unblocked(thread_current()))
			continue;'

# tm6: the SIGCONTs are counted after the foreground group is read.
mutate tm6 '		sequence = process_continue_sequence(process);
' '' '		foreground = tty->foreground_pgrp;
' '		foreground = tty->foreground_pgrp;
		sequence = process_continue_sequence(process);
'

# tm7: the branch for a caught stop signal asks for a deliverable signal.
mutate tm7 '		if (decision != 0) {
			(void)process_signal_pgrp(' '		if (decision != 0) {
			(void)signal_pending_unblocked(curthread);
			(void)process_signal_pgrp('

# tm8: the stop is taken directly, hiding the signal from a tracer.
mutate tm8 '		job_stop = signal_job_stop_current(thread_current(), signo,
		    &stop_info, sequence);
' '		process_stop_for_signal(signo, sequence);
'
# tm9: the answer of the stop is not checked.
mutate tm9 '		if (job_stop == SIGNAL_JOB_STOP_INTERRUPT)
			return EINTR;
' ''
# tm10: the answer of the stop no longer ends the call.
mutate tm10 '		if (job_stop == SIGNAL_JOB_STOP_INTERRUPT)
			return EINTR;' '		if (job_stop == SIGNAL_JOB_STOP_INTERRUPT)
			continue;'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
