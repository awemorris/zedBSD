#!/bin/sh
# Mutation check of tests/gpu-wait-deadline-host-test.c.
#
#   sh tests/gpu-wait-deadline-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/drivers/gpu/gpu.c; the
# test, built against the copy, must FAIL.  Prints `gmN: KILLED` or `gmN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived
# or did not apply.  The unmutated source must PASS first.  The tree's source
# is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/drivers/gpu/gpu.c
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/gpu-wait-deadline-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DHAL_ARCH_X86_64 \
		-DGPU_WAIT_DEADLINE_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/drivers/gpu" \
		-no-pie -Wl,--unresolved-symbols=ignore-all \
		"$ROOT/tests/gpu-wait-deadline-host-test.c" -o "$WORK/$1" \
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

# gm1: a finite wait starts over when the call runs again.
mutate gm1 '	error = syscall_restart_deadline_after(ticks, deadline);' '	*deadline = clock_ticks() + ticks;
	error = 0;'
# gm2: the reset's wait starts over when the call runs again.
mutate gm2 '	error = syscall_restart_deadline_after(kern_ms_to_ticks(wait_ms), &deadline);' '	deadline = gpu_monitor_deadline(wait_ms);
	error = 0;'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
