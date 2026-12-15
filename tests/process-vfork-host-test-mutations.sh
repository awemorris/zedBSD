#!/bin/sh
# Mutation check of tests/process-vfork-host-test.c.
#
#   sh tests/process-vfork-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/process.c; the
# test, built against the copy, must FAIL (its log holds a "FAIL" line; a
# build that fails does not count as killed).  Prints `mN: KILLED (the check)`
# or `mN: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply, or did not build.  The unmutated source must PASS
# first.  The tree's source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/process.c
WORK=${1:-$ROOT/build/tmp/process-vfork-mut}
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
		-DPROCESS_VFORK_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/process-vfork-host-test.c" -o "$WORK/$1" \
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

# m1: the parent counts itself out of the child when the child already took
# the wait (the test must not be written as an equality with NULL).
mutate m1 'if (child->vfork_wait == wait) {' 'if (child->vfork_wait == NULL) {'
# m2: the leaving parent does not drop its reference to the child.
mutate m2 '	vfork_wait_detach(wait);
	process_release(wait->child_process);' '	vfork_wait_detach(wait);'
# m3: a kill returns EINTR instead of ending the thread.
mutate m3 'exit1_signal(SIGKILL);

	/* A retirement' '(void)0;

	/* A retirement'
# m4: the tie to the wait takes no reference.
mutate m4 '	process_ref(child);
	wait->child_process = child;' '	wait->child_process = child;'
# m5: the wait's lock is held across the inspection.
mutate m5 '		spin_unlock_irqrestore(&wait->lock, irq);
		fatal = signal_fatal_pending(curthread);' '		fatal = signal_fatal_pending(curthread);'

# m6: the leaving parent does not wait for a child between its two sections.
mutate m6 '	while (!wait->released) {
		sequence' '	while (0) {
		sequence'
# m7: a parent that finds the wait taken goes on without waiting.
mutate m7 '	if (vfork_wait_unhook(wait))
		return;
' '	(void)vfork_wait_unhook(wait);
	return;
'
# m8: the wait loop of the leaving parent gives interrupts back wrongly.
mutate m8 '		(void)waitq_sleep(&wait->waitq, &wait->lock, sequence, 0, 0);
	}
	spin_unlock_irqrestore(&wait->lock, irq);' '		(void)waitq_sleep(&wait->waitq, &wait->lock, sequence, 0, 0);
	}
	spin_unlock_irqrestore(&wait->lock, irq & 0);'
# m9: the unhook gives interrupts back wrongly.
mutate m9 '	spin_unlock_irqrestore(&child->lock, irq);

	/* Reports whether the child is out of reach of the wait. */' '	spin_unlock_irqrestore(&child->lock, irq & 0);

	/* Reports whether the child is out of reach of the wait. */'
# m10: the reference to the child is dropped with the wait'"'"'s lock held.
mutate m10 '	spin_unlock_irqrestore(&wait->lock, irq);

	/* The child no longer uses this address space. */
	process_release(wait->child_process);' '	/* The child no longer uses this address space. */
	process_release(wait->child_process);
	spin_unlock_irqrestore(&wait->lock, irq);'
# m11: a leaving parent drops the reference to the child with a lock held.
mutate m11 '	vfork_wait_detach(wait);
	process_release(wait->child_process);

	/* A kill ends' '	vfork_wait_detach(wait);
	irq = spin_lock_irqsave(&wait->lock);
	process_release(wait->child_process);
	spin_unlock_irqrestore(&wait->lock, irq);

	/* A kill ends'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
