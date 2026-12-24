#!/bin/sh
# Mutation check of tests/signal-init-host-test.c.
#
#   sh tests/signal-init-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/signal.c; the
# test, built against the copy, must FAIL its checks (a failure to build is
# not a kill).  Prints `imN: KILLED` or `imN: SURVIVED` and a last line with
# the count; exits 1 if any mutation survived or did not apply.  The
# unmutated source must PASS first.  The tree's source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/signal.c
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/signal-init-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.  Returns
# 2 if the build fails and 1 if the test's checks fail.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DKERN_TEST_CHECKPOINTS -DHAL_ARCH_X86_64 \
		-DSIGNAL_INIT_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/signal-init-host-test.c" -o "$WORK/$1" \
		>"$WORK/$1.log" 2>&1 || return 2
	"$WORK/$1" >>"$WORK/$1.log" 2>&1 || return 1
	return 0
}

# mutate ID OLD NEW: replaces the first OLD (an exact string) with NEW in a
# copy and runs the test, which must fail a check.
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
			echo "$id: KILLED"
		else
			echo "$id: DIED WITHOUT A CHECK FAILURE"
			survived=$((survived + 1))
		fi
		;;
	*)
		echo "$id: BUILD FAILED"
		survived=$((survived + 1))
		;;
	esac
}

build_run base "$SRC" || { echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

# im1: init is spared nothing.
mutate im1 '	if (process->pid != 1 || info == NULL)' '	if (process->pid != 0 || info == NULL)'
# im2: every process is spared.
mutate im2 '	if (process->pid != 1 || info == NULL)' '	if (info == NULL)'
# im3: a signal init handles is dropped too.
mutate im3 '	if (sending && process->signal_actions[signo].handler' '	if (0 && process->signal_actions[signo].handler'
# im4: the kernel's own kill and stop are dropped.
mutate im4 '		if (info->code == SI_KERNEL)' '		if (0)'
# im5: a kill and a stop from a program are not dropped.
mutate im5 '		if (info->code == SI_KERNEL)' '		if (1)'
# im14: a kill and a stop are judged like the other signals.
mutate im14 '	if (signo == SIGKILL || signo == SIGSTOP) {
		if (info->code' '	if (0) {
		if (info->code'
# im6: a fault is dropped.
mutate im6 '	if (info->code > 0 && info->code != SI_KERNEL)' '	if (0)'
# im15: only the first code of a fault is taken for one.
mutate im15 '	if (info->code > 0 && info->code != SI_KERNEL)' '	if (info->code == 1)'
# im7: what the kernel sends for a terminal or a pipe is taken for a fault.
mutate im7 '	if (info->code > 0 && info->code != SI_KERNEL)' '	if (info->code > 0)'
# im8: a blocked signal is dropped when it is sent.
mutate im8 '	for (thread = process->threads; sending && thread != NULL;' '	for (thread = process->threads; 0 && thread != NULL;'
# im9: the mask is asked about on delivery too.
mutate im9 '	for (thread = process->threads; sending && thread != NULL;' '	for (thread = process->threads; thread != NULL;'
# im10: a signal that is unblocked ends init.
mutate im10 '		if (spared && signo != SIGKILL)' '		if (0 && spared)'
# im11: the kill a tracer puts in the place of a signal is dropped.
mutate im11 '		if (spared && signo != SIGKILL)' '		if (spared)'
# im12: a signal sent to the process is not looked at.
mutate im12 '		dropped = signal_init_spared(process, signo, info, 1);
	if (dropped) {
		spin_unlock_irqrestore(&process->lock, irq);
		signal_timer_completions_run(process, completions, completion_count);
		signal_timer_complete_one(process, info);
		if (signo == SIGCONT)
			(void)process_continue(process, 1);
		return 0;
	}

	/* Queued' '		dropped = 0;
	if (dropped) {
		spin_unlock_irqrestore(&process->lock, irq);
		signal_timer_completions_run(process, completions, completion_count);
		signal_timer_complete_one(process, info);
		if (signo == SIGCONT)
			(void)process_continue(process, 1);
		return 0;
	}

	/* Queued'
# im13: a signal sent to one thread is not looked at.
mutate im13 '		dropped = signal_init_spared(process, signo, info, 1);
	if (dropped) {
		spin_unlock_irqrestore(&process->lock, irq);
		signal_timer_completions_run(process, completions, completion_count);
		signal_timer_complete_one(process, info);
		if (signo == SIGCONT)
			(void)process_continue(process, 1);
		return 0;
	}

	/* Keeps' '		dropped = 0;
	if (dropped) {
		spin_unlock_irqrestore(&process->lock, irq);
		signal_timer_completions_run(process, completions, completion_count);
		signal_timer_complete_one(process, info);
		if (signo == SIGCONT)
			(void)process_continue(process, 1);
		return 0;
	}

	/* Keeps'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
