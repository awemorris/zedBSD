#!/bin/sh
# Mutation check of tests/hal-percpu-index-host-test.c.
#
#   sh tests/hal-percpu-index-host-test-mutations.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR must be one that
# holds no result of an earlier run.
#
# Each mutation changes one thing in a copy of src/hal/percpu-index.h (and
# the header it includes); the test, built with gcc and with clang, must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any
# mutation survived, did not apply, or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/hal-percpu-index-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header and runs the test built by each compiler.
mutate() {
	id=$1
	expr=$2
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	mkdir -p "$WORK/$id/src/hal" "$WORK/$id/tests"
	cp "$ROOT/src/hal/percpu-index.h" "$ROOT/src/hal/fatal-guard.h" "$WORK/$id/src/hal/"
	cp "$ROOT/tests/hal-percpu-index-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/src/hal/percpu-index.h"
	if cmp -s "$ROOT/src/hal/percpu-index.h" "$WORK/$id/src/hal/percpu-index.h"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	for cc in gcc clang; do
		if ! $cc -std=gnu11 -O1 -g -Wall -Wextra -I"$ROOT/include" \
		    -fsanitize=address,undefined -fno-sanitize-recover=all \
		    "$WORK/$id/tests/hal-percpu-index-host-test.c" \
		    -o "$WORK/$id/test-$cc" >"$WORK/$id/build-$cc.log" 2>&1; then
			echo "$id: DID NOT BUILD with $cc"
			survived=$((survived + 1))
			return
		fi
		if timeout 60 "$WORK/$id/test-$cc" >"$WORK/$id/run-$cc.log" 2>&1; then
			echo "$id: SURVIVED with $cc"
			survived=$((survived + 1))
			return
		fi
	done
	echo "$id: KILLED ($(grep -m1 -E '^FAIL|ERROR' "$WORK/$id/run-clang.log"))"
}

# M1: the end check is > for >=.
mutate M1 's/index >= count/index > count/'
# M2: the check for an address inside a record is gone.
mutate M2 's/if \(offset % size != 0U\)\n\t\treturn HAL_FATAL_GUARD_CPU_UNKNOWN;//'
# M3: the offset in bytes is returned for the index.
mutate M3 's/return \(unsigned\)index;/return (unsigned)offset;/'
# M4: the end check compares the offset in bytes with the count.
mutate M4 's/index >= count/offset >= count/'
# M5: the end check is gone.
mutate M5 's/if \(index >= count\)\n\t\treturn HAL_FATAL_GUARD_CPU_UNKNOWN;//'
# M6: the inside check is a mask, right for a power of two only.
mutate M6 's/offset % size != 0U/(offset & (size - 1U)) != 0U/'
# M7: an address that starts no record gives 0.
mutate M7 's/return HAL_FATAL_GUARD_CPU_UNKNOWN;/return 0U;/g'

echo "mutations: 7, not killed: $survived"
test "$survived" -eq 0
