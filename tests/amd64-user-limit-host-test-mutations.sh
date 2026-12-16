#!/bin/sh
# Mutation check of tests/amd64-user-limit-host-test.sh.
#
#   sh tests/amd64-user-limit-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/space.c; the
# check must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`; exits 1 if
# any mutation survived or did not apply.  The directories under WORKDIR are
# reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-user-limit-mut}
SRC=src/hal/x86_64/space.c
mkdir -p "$WORK"
survived=0

# mutate ID PERL-EXPRESSION
mutate() {
	id=$1
	expr=$2
	mkdir -p "$WORK/$id/src/hal/x86_64"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/amd64-user-limit-host-test.sh" "$WORK/$id" "$WORK/$id/out" \
	    >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# Unmutated copy first: it must pass.
mkdir -p "$WORK/M0/src/hal/x86_64"
cp "$ROOT/$SRC" "$WORK/M0/$SRC"
if sh "$ROOT/tests/amd64-user-limit-host-test.sh" "$WORK/M0" "$WORK/M0/out" >"$WORK/M0/run.log" 2>&1; then
	echo "M0 (unmutated): PASS"
else
	echo "M0 (unmutated): FAIL"
	exit 1
fi

# M1: the limit is back at the top of the canonical lower half.
mutate M1 's/(#define AMD64_USER_LIMIT\s+)0x00007ffffffff000ULL/${1}0x0000800000000000ULL/'
# M2: the limit is not a page boundary.
mutate M2 's/(#define AMD64_USER_LIMIT\s+)0x00007ffffffff000ULL/${1}0x00007ffffffff800ULL/'
# M3: the static assertion is gone.
mutate M3 's/typedef char amd64_user_limit_hole_assert\[\n[^\n]*\n//'
# M4: the published range is a number of its own.
mutate M4 's/\*limit = AMD64_USER_LIMIT;/*limit = 0x0000800000000000ULL;/'
# M5: the map check is a number of its own.
mutate M5 's/address >= AMD64_USER_LIMIT/address >= 0x0000800000000000ULL/'
# M6: the limit is above the top of the lower half.
mutate M6 's/(#define AMD64_USER_LIMIT\s+)0x00007ffffffff000ULL/${1}0x0001000000000000ULL/'

echo "survived: $survived"
[ $survived -eq 0 ]
