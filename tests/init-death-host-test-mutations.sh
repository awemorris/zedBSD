#!/bin/sh
# Mutation check of tests/init-death-host-test.c on the end of init: the
# minute that tells an early end, the wait for a system sleep under way, the
# signals and who gets them, the close of process creation, the waits and their
# limits, the thermal guard, the reason that is shown, and the writing of the
# volumes by a thread of their own.
#
#   sh tests/init-death-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/init.c; the test must
# FAIL one of its checks, or run out of time.  Every copy is built and checked
# by tests/init-death-host-test.sh, so the same check of the objects guards
# each run.  Prints `NAME: KILLED` or `NAME: SURVIVED` and a last line with
# the count; exits 1 if any mutation survived or did not apply.  The unmutated
# source must PASS first.
#
# No file of the tree is changed and nothing is removed: without a WORKDIR a
# new directory is made under build/tmp each run.  A WORKDIR given by name
# must not exist yet.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir "$WORK" || exit 1
else
	WORK=$(mktemp -d "$ROOT/build/tmp/init-death-mut.XXXXXX") || exit 1
fi
echo "work directory: $WORK"
INIT=src/kern/init.c
survived=0
n=0

# run_test NAME INIT_COPY: runs the whole test against the copy.
run_test() {
	INIT_C=$2 sh "$ROOT/tests/init-death-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
}

# mutate ID PERL-EXPRESSION: applies the expression to a copy of init.c and
# expects the test to fail a check or run out of time.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir "$WORK/$id.tree" || exit 1
	copy=$WORK/$id.tree/init.c
	cp "$ROOT/$INIT" "$copy" || exit 1
	perl -0pi -e "$expr" "$copy" || exit 1
	if cmp -s "$ROOT/$INIT" "$copy"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if run_test "$id" "$copy"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q 'FAIL [^(]*:[0-9]*: ' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -m1 -o 'FAIL [^(]*:[0-9]*: .*' "$WORK/$id.log"))"
	elif grep -q ': FAIL ()' "$WORK/$id.log"; then
		echo "$id: KILLED (time or crash: $(grep -m1 ': FAIL ()' "$WORK/$id.log"))"
	else
		echo "$id: FAILED WITHOUT A CHECK (see $WORK/$id.log)"
		survived=$((survived + 1))
	fi
}

run_test base "$ROOT/$INIT" || {
	echo "unmutated source fails"
	cat "$WORK/base.log"
	exit 1
}

# The minute is compared the other way round.
mutate early-inverted 's/lived < INIT_EARLY_MS/lived >= INIT_EARLY_MS/'
# The minute counts from the start of the machine.
mutate start-not-noted 's/init_started = sched_ticks\(\);/init_started = 0U;/'
# No SIGTERM is sent.
mutate no-sigterm 's/left = init_signal_others\(SIGTERM\);/left = init_signal_others(0);/'
# init itself is not left out.
mutate stops-init 's/if \(process->pid == 1\)\n\t\treturn false;\n//'
# A process that has ended is still counted.
mutate counts-zombie 's/if \(state == PROCESS_ZOMBIE\)\n\t\treturn false;\n//'
# The creation of processes stays open.
mutate no-close 's/\tprocess_creation_close\(\);\n//'
# The creation of processes is closed only after the SIGKILL.
mutate close-after-kill 's/(\tprocess_creation_close\(\);\n)(.*?init_wait_others\(SIGKILL, INIT_STOP_GRACE_MS\);\n)/$2$1/s'
# SIGKILL is not sent again.
mutate kill-not-resent 's/left = init_signal_others\(resend\);/left = init_signal_others(0);/'
# init's own threads are not counted.
mutate own-threads-uncounted 's/left \+= threads;/(void)threads;/'
# The waits have no deadline.
mutate no-deadline 's/\t\tif \(now >= deadline\)\n\t\t\tbreak;\n/\t\t(void)deadline;\n/'
# The guard's claim is not looked at.
mutate claim-ignored 's/if \(claim != 0\)/if (claim != 0 && 0)/'
# The idle machine does not look at the thermal emergency.
mutate idle-no-heat 's/if \(owns_stop\)\n\t\t\tinit_power_off_if_hot\(\);/(void)owns_stop;/'
# The addresses are shown for every signal.
mutate addresses-always 's/if \(fault && thread->fault_vector != 0U\)/if (thread->fault_vector != 0U || fault || 1)/'
# The wait for the writing sleeps once and no more.
mutate wait-once 's/(\(void\)waitq_sleep\(&init_end_queue, &init_end_lock, observed, deadline, 0U\);\n)/$1\t\tbreak;\n/'
# A state the writer has gone past does not count.
mutate state-equal 's/init_writeout\.state >= state/init_writeout.state == state/'
# No try is ever the last.
mutate last-never 's/last = 1;/last = 0;/'
# The 200 seconds are compared the other way round.
mutate retry-until-inverted 's/if \(now >= retry_until\)/if (now < retry_until)/'
# The writing is reported only after the console is given back.
mutate written-after-text 's/(\tinit_writeout_move\(INIT_WRITE_WRITTEN\);\n)(\n.*?init_text_return\(\);\n)/$2$1/s'
# Nobody is woken.
mutate no-wake 's/\twaitq_wake_all\(&init_end_queue\);\n//g'
# The end of init does not write the volumes.
mutate no-write 's/\tinit_write_volumes\(\);\n/\t(void)init_write_volumes;\n/'
# The console is not shown before the writing.
mutate no-first-reveal 's/\tkern_text_reveal\(\);\n//'
# The waiter has no deadline for the writing.
mutate no-waiter-deadline 's/init_wait_until\(now \+ wait, INIT_WRITE_WRITTEN\)/init_wait_until(0U, INIT_WRITE_WRITTEN)/'
# A system sleep under way is not waited for.
mutate no-sleep-wait 's/\tinit_wait_sleep_end\(\);\n/\t(void)init_wait_sleep_end;\n/'
# The wait for a system sleep has no limit.
mutate sleep-wait-unbounded 's/polls < INIT_SLEEP_POLLS;/polls < ~0U;/'
# An early wake shortens a look's pause in the wait for a system sleep.
mutate sleep-wait-short 's/init_sleep_for\(INIT_STOP_POLL_MS\);/sched_sleep(sched_ticks() + kern_ms_to_ticks(INIT_STOP_POLL_MS));/'
# init marks its end only after the thermal guard's claim.
mutate ended-marked-late 's/(\t__atomic_store_n\(&init_ended, 1U, __ATOMIC_SEQ_CST\);\n)(.*?#endif\n)/$2$1/s'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
