#!/bin/sh
# Mutation check of tests/signal-thread-kill-host-test.c.
#
#   sh tests/signal-thread-kill-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/signal.c; the
# test, built against the copy, must FAIL its checks (a failure to build is
# not a kill).  Prints `tmN: KILLED` or `tmN: SURVIVED` and a last line with
# the count; exits 1 if any mutation survived or did not apply.  The
# unmutated source must PASS first.  The tree's source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/signal.c
WORK=${1:-${TMPDIR:-/tmp}/signal-thread-kill-mut}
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
		-DSIGNAL_THREAD_KILL_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/signal-thread-kill-host-test.c" -o "$WORK/$1" \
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

# tm1: the promotion of SIGKILL to the process is removed.
mutate tm1 '	if (signo == SIGKILL)
		return signal_send_process_info(process, SIGKILL, info);' '	if (0)
		return signal_send_process_info(process, SIGKILL, info);'
# tm2: every signal is promoted to the process.
mutate tm2 '	if (signo == SIGKILL)
		return signal_send_process_info(process, SIGKILL, info);' '	if (signo != 0)
		return signal_send_process_info(process, signo, info);'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
