#!/bin/sh
# Mutation check of tests/signal-fatal-host-test.c.
#
#   sh tests/signal-fatal-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/signal.c; the
# test, built against the copy, must FAIL.  Prints `mN: KILLED` or `mN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived
# or did not apply.  The unmutated source must PASS first.  The tree's source
# is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/signal.c
WORK=${1:-${TMPDIR:-/tmp}/signal-fatal-mut}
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
		-DSIGNAL_FATAL_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/signal-fatal-host-test.c" -o "$WORK/$1" \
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

# m1: the process's pending set is not looked at.
mutate m1 '	if (((thread->signal_pending | process->signal_pending) &' \
	'	if (((thread->signal_pending | (process->signal_pending & 0)) &'
# m2: a retirement is looked at before a kill.
mutate m2 '	if (signal_kill_pending_locked(thread) ||' \
	'	if (thread->terminate_requested)
		fatal = SIGNAL_FATAL_RETIRE;
	else if (signal_kill_pending_locked(thread) ||'
# m3: an exiting process is not looked at.
mutate m3 'process->state == PROCESS_EXITING)
		fatal = SIGNAL_FATAL_KILL;' '0)
		fatal = SIGNAL_FATAL_KILL;'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
