#!/bin/sh
# Mutation check of tests/wait-cancel-syscall-host-test.c.
#
#   sh tests/wait-cancel-syscall-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/syscall.c; the test,
# built against the copy, must FAIL.  Prints `wmN: KILLED` or `wmN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived
# or did not apply.  The unmutated source must PASS first.  The tree's source
# is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/syscall.c
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/wait-cancel-syscall-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
		-DWAIT_CANCEL_SYSCALL_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" -no-pie \
		-Wl,--unresolved-symbols=ignore-all \
		"$ROOT/tests/wait-cancel-syscall-host-test.c" -o "$WORK/$1" \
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

# wm1: a sigreturn may run again.
mutate wm1 '	if (number == KERN_SYS_sigreturn)
		return 1;' '	if (number == KERN_SYS_sigreturn)
		return 0;'
# wm2: a close may run again.
mutate wm2 '	if (number == KERN_SYS_close)
		return 1;' '	if (number == KERN_SYS_close)
		return 0;'
# wm3: a call that runs once still runs again after a stop of another thread.
mutate wm3 '		if (syscall_runs_once(dispatch_number))
			break;' '		if (syscall_runs_once(dispatch_number) &&
		    !thread->stop_interrupted)
			break;'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
