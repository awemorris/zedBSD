#!/bin/sh
# Mutation check of tests/errno-unique-host-test.sh.
#
#   sh tests/errno-unique-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of include/uapi/errno.h or
# src/libc/string.c; the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived or did not apply.  The directories under WORKDIR are reused, never
# removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/errno-unique-mut}
survived=0
n=0
mkdir -p "$WORK"

# Prepares a copy of the headers for mutation ID and echoes nothing.
copy_include() {
	mkdir -p "$WORK/$1"
	cp -r "$ROOT/include" "$WORK/$1/"
}

# mutate_errno ID PERL-EXPRESSION: changes the copy of errno.h and runs the test on it.
mutate_errno() {
	id=$1
	expr=$2
	n=$((n + 1))
	copy_include "$id"
	perl -0pi -e "$expr" "$WORK/$id/include/uapi/errno.h"
	if cmp -s "$ROOT/include/uapi/errno.h" "$WORK/$id/include/uapi/errno.h"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ERRNO_TEST_ROOT="$WORK/$id" sh "$ROOT/tests/errno-unique-host-test.sh" "$WORK/$id/out" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") cases failed)"
	fi
}

# mutate_string ID PERL-EXPRESSION: changes a copy of string.c and runs the test with it.
mutate_string() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	cp "$ROOT/src/libc/string.c" "$WORK/$id/string.c"
	perl -0pi -e "$expr" "$WORK/$id/string.c"
	if cmp -s "$ROOT/src/libc/string.c" "$WORK/$id/string.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if STRING_C="$WORK/$id/string.c" sh "$ROOT/tests/errno-unique-host-test.sh" "$WORK/$id/out" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") cases failed)"
	fi
}

# M1: EHOSTDOWN takes the number of EHOSTUNREACH.
mutate_errno M1 's/#define EHOSTDOWN 82/#define EHOSTDOWN 43/'
# M2: strerror has no description for EHOSTDOWN.
mutate_string M2 's/\t\{ EHOSTDOWN, "Host is down" \},\n//'
# M3: EHOSTDOWN moves to another free number.
mutate_errno M3 's/#define EHOSTDOWN 82/#define EHOSTDOWN 83/'
# M4: EHOSTDOWN is not defined at all.
mutate_errno M4 's/#define EHOSTDOWN 82\n//'
# M5: strerror gives EHOSTDOWN the text of another error.
mutate_string M5 's/"Host is down"/"Timer expired"/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
