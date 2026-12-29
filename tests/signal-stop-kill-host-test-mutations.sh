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
# mk1: the mask of a sigsuspend() is put back before the stop.
mutate mk1 '			process_stop_for_signal(signo, continue_sequence);' '			irq = spin_lock_irqsave(&process->lock);
			if (thread->signal_suspended) {
				thread->signal_mask = thread->signal_suspend_mask;
				thread->signal_suspended = 0;
			}

			spin_unlock_irqrestore(&process->lock, irq);
			process_stop_for_signal(signo, continue_sequence);'
# sq1: at the end of a call the SIGCONTs are counted after the lock is let go.
mutate sq1 '	continue_sequence = process->continue_sequence;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Completes a timer notification. */' '	spin_unlock_irqrestore(&process->lock, irq);
	continue_sequence = process->continue_sequence;

	/* Completes a timer notification. */'
# sq2: the same on the way to user mode.
mutate sq2 '	continue_sequence = process->continue_sequence;

	spin_unlock_irqrestore(&process->lock, irq);

	/*
	 * A signal the tracer put in place of a stop already completed any
	 * timer notification when that stop was taken.
	 */
	if (replaced == 0)
		signal_timer_complete_one(process, &selected_info);' '	spin_unlock_irqrestore(&process->lock, irq);
	continue_sequence = process->continue_sequence;

	/*
	 * A signal the tracer put in place of a stop already completed any
	 * timer notification when that stop was taken.
	 */
	if (replaced == 0)
		signal_timer_complete_one(process, &selected_info);'

# cl1: the signal is not moved to the thread.
mutate cl1 '	signal_take_process_locked(process, signo, completed);
	thread->signal_info[signo] = *completed;
	thread->signal_info[signo].timer_generation = 0;
	thread->signal_pending |= SIGNAL_BIT(signo);' '	(void)completed;'
# cl2: a default action moves to the thread too.
mutate cl2 '	if (process->signal_actions[signo].handler == (uintptr_t)SIG_DFL)
		return 1;' '	if (0)
		return 1;'
# cl3: a retiring thread takes the signal with it.
mutate cl3 '	if (thread->terminate_requested)
		return 1;' '	if (0)
		return 1;'
# cl4: a signal the thread has already is taken from the process too.
mutate cl4 '	/* The thread has one already, and one record holds it. */
	if ((thread->signal_pending & SIGNAL_BIT(signo)) != 0)' '	/* The thread has one already, and one record holds it. */
	if (0)'
# cl5: the signal is taken before the stop.
mutate cl5 '	if (signal_interrupting_locked(thread) != 0)
		interrupt_pending = 1;' '	if (signal_interrupt_claim_locked(thread, &claimed_info) != 0)
		interrupt_pending = 1;'
# cl6: the signal is not looked at again after the stop.
mutate cl6 '
	claimed = signal_interrupt_claim_locked(thread, &claimed_info);
' '
	claimed = 1;
'
# cl7: a signal that came only during the stop interrupts the call.
mutate cl7 '	if (interrupt_pending == 0)' '	if (0 && interrupt_pending == 0)'
# cl8: the timer of a signal taken without a stop is not completed.
mutate cl8 '		spin_unlock_irqrestore(&process->lock, irq);

		signal_timer_complete_one(process, &claimed_info);' '		spin_unlock_irqrestore(&process->lock, irq);'
# cl9: the timer of a signal taken after a stop is not completed.
mutate cl9 '
	signal_timer_complete_one(process, &claimed_info);
' '
'
# cl10: the thread record keeps the timer notification completed already.
mutate cl10 '	thread->signal_info[signo].timer_generation = 0;
' ''
# cl11: a call is not told that the signal it took is its own.
mutate cl11 '		if (claimed != 0)
			return SIGNAL_STOP_RETURN_INTERRUPT;' '		if (claimed != 0)
			return SIGNAL_STOP_RETURN_NONE;'
# cl12: a sigtimedwait() ended by another signal does not note it.
mutate cl12 '			thread->signal_interrupted = 1;
' ''

# jm1: a traced process stops without a report.
mutate jm1 '	/* A process nobody traces stops without a report. */
	if (!process->traced) {' '	/* A process nobody traces stops without a report. */
	if (1) {'
# jm2: the signal the tracer chose goes back to pending instead of the thread field.
mutate jm2 '	thread->signal_trace_signo = delivered;
	thread->signal_trace_info = *info;' '	thread->signal_pending |= SIGNAL_BIT(delivered);'
# jm3: whatever the tracer chose is dropped.
mutate jm3 '	if (delivered == 0)
		return SIGNAL_JOB_STOP_DONE;' '	if (delivered >= 0)
		return SIGNAL_JOB_STOP_DONE;'
# jm4: the check for a signal already waiting is removed.
mutate jm4 '	if (thread->signal_trace_signo != 0) {
		spin_unlock_irqrestore(&process->lock, irq);' '	if (0) {
		spin_unlock_irqrestore(&process->lock, irq);'
# jm5: the signal the tracer chose is taken before a kill.
mutate jm5 '	if ((pending & SIGNAL_BIT(SIGKILL)) != 0) {
		signo = SIGKILL;
	} else if (thread->signal_trace_signo != 0) {
		signo = thread->signal_trace_signo;
		replaced = 1;
	} else {' '	if (thread->signal_trace_signo != 0) {
		signo = thread->signal_trace_signo;
		replaced = 1;
	} else if ((pending & SIGNAL_BIT(SIGKILL)) != 0) {
		signo = SIGKILL;
	} else {'
# jm6: a stop signal the process handles stops it all the same.
mutate jm6 '	    (delivered == SIGSTOP || action.handler == (uintptr_t)SIG_DFL)) {' '	    (delivered == SIGSTOP || action.handler != (uintptr_t)SIG_IGN)) {'
# jm7: a blocked signal is not left pending.
mutate jm7 '	if (blocked != 0) {' '	if (blocked != 0 && 0) {'
# jm8: an ignored signal is not dropped.
mutate jm8 '	if (ignored != 0)
		return SIGNAL_JOB_STOP_DONE;' '	if (ignored != 0 && 0)
		return SIGNAL_JOB_STOP_DONE;'
# jm9: a kill during the report does not end the call.
mutate jm9 '	if (fatal != SIGNAL_FATAL_NONE)
		return SIGNAL_JOB_STOP_INTERRUPT;' '	if (fatal != SIGNAL_FATAL_NONE && 0)
		return SIGNAL_JOB_STOP_INTERRUPT;'
# jm10: the signal the tracer chose is offered to the tracer again.
mutate jm10 '	if (replaced == 0) {
		if (signo == SIGTRAP)' '	if (1) {
		if (signo == SIGTRAP)'
# jm11: a tracer that went away leaves no stop.
mutate jm11 '	if (delivered < 0) {
		process_stop_for_signal(signo, continue_sequence);
		return SIGNAL_JOB_STOP_DONE;' '	if (delivered < 0) {
		return SIGNAL_JOB_STOP_DONE;'
# jm12: the same stop signal does not stop the process again.
mutate jm12 '	if (is_stop != 0 &&' '	if (0 && is_stop != 0 &&'
# jm13: the interrupt is not passed on to the call.
mutate jm13 '	if (job_stop == SIGNAL_JOB_STOP_INTERRUPT)
		return SIGNAL_STOP_RETURN_INTERRUPT;' '	if (job_stop == SIGNAL_JOB_STOP_INTERRUPT && 0)
		return SIGNAL_STOP_RETURN_INTERRUPT;'
# jm14: a replaced signal completes its timer notification a second time.
mutate jm14 '	if (replaced == 0)
		signal_timer_complete_one(process, &selected_info);' '	if (1)
		signal_timer_complete_one(process, &selected_info);'
# jm15: a stop signal passed on by the tracer uses the current continue count.
mutate jm15 '		process_stop_for_signal(delivered, continue_sequence);' '		process_stop_for_signal(delivered, process->continue_sequence);'
# jm16: a replaced SIGTRAP is still offered to the tracer a second time.
mutate jm16 '	if (replaced == 0) {
		if (signo == SIGTRAP)
			offer_stop = 1;
		else if (signo != SIGKILL && process->traced)
			offer_stop = 1;
	}' '	if (signo == SIGTRAP)
		offer_stop = 1;
	else if (replaced == 0 && signo != SIGKILL && process->traced)
		offer_stop = 1;'

# jm17: a signal pending on the thread already is described anew.
mutate jm17 '		if ((thread->signal_pending & SIGNAL_BIT(delivered)) == 0) {' '		if (1) {'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
