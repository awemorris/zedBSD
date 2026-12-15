#!/bin/sh
# Mutation check of tests/waitq-killable-host-test.c.
#
#   sh tests/waitq-killable-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/waitq.c; the
# test, built against the copy, must FAIL.  Prints `mN: KILLED` or `mN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived
# or did not apply.  The unmutated source must PASS first.  The tree's source
# is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/waitq.c
WORK=${1:-${TMPDIR:-/tmp}/waitq-killable-mut}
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
		-DWAITQ_KILLABLE_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/waitq-killable-host-test.c" -o "$WORK/$1" \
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
# m1: the inspection after the sleep is not made.
mutate m1 '/* Surfaces a kill or a retirement that arrived during the sleep. */
	if (killable) {' '/* Surfaces a kill or a retirement that arrived during the sleep. */
	if (0) {'
# m2: a killable sleep uses the plain scheduler sleep.
mutate m2 'if ((flags & (WAITQ_INTERRUPTIBLE | WAITQ_KILLABLE)) != 0)
		(void)sched_sleep_locked_interruptible(' 'if ((flags & WAITQ_INTERRUPTIBLE) != 0)
		(void)sched_sleep_locked_interruptible('
# m3: the inspection before the sleep runs with the condition lock held.
mutate m3 'spin_unlock(condition_lock);
		fatal = signal_fatal_pending(thread);
		spin_lock(condition_lock);

		if (fatal' 'fatal = signal_fatal_pending(thread);

		if (fatal'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
