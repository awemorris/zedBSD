#!/bin/sh
# Mutation check of tests/process-vfork-host-test.c.
#
#   sh tests/process-vfork-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/process.c; the
# test, built against the copy, must FAIL.  Prints `mN: KILLED` or `mN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived
# or did not apply.  The unmutated source must PASS first.  The tree's source
# is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/process.c
WORK=${1:-${TMPDIR:-/tmp}/process-vfork-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DKERN_TEST_CHECKPOINTS -DKERN_PROCESS_TEST -I"$ROOT/src/kern/proc" \
		-DPROCESS_VFORK_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/process-vfork-host-test.c" -o "$WORK/$1" \
		>"$WORK/$1.log" 2>&1 || return 2
	"$WORK/$1" >>"$WORK/$1.log" 2>&1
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
	if build_run "$id" "$WORK/$id.c"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

build_run base "$SRC" || { echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

[ "$survived" -eq 0 ]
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

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
