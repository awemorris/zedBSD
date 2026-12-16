#!/bin/sh
# Mutation check of tests/tls-range-host-test.sh.
#
#   sh tests/tls-range-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of include/kern/tls-range.h; the
# test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`; exits 1 if
# any mutation survived or did not apply.  The directories under WORKDIR are
# reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/tls-range-mut}
H=include/kern/tls-range.h
mkdir -p "$WORK"
survived=0

# mutate ID PERL-EXPRESSION
mutate() {
	id=$1
	expr=$2
	mkdir -p "$WORK/$id/include/kern" "$WORK/$id/include/uapi"
	cp "$ROOT/include/uapi/tls.h" "$WORK/$id/include/uapi/tls.h"
	cp "$ROOT/$H" "$WORK/$id/$H"
	perl -0pi -e "$expr" "$WORK/$id/$H"
	if cmp -s "$ROOT/$H" "$WORK/$id/$H"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/tls-range-host-test.sh" "$WORK/$id" "$WORK/$id/out" \
	    >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# Unmutated copy first: it must pass.
mkdir -p "$WORK/M0/include/kern" "$WORK/M0/include/uapi"
cp "$ROOT/include/uapi/tls.h" "$WORK/M0/include/uapi/tls.h"
cp "$ROOT/$H" "$WORK/M0/$H"
if sh "$ROOT/tests/tls-range-host-test.sh" "$WORK/M0" "$WORK/M0/out" >"$WORK/M0/run.log" 2>&1; then
	echo "M0 (unmutated): PASS"
else
	echo "M0 (unmutated): FAIL"
	exit 1
fi

# M1: the limit itself is accepted.
mutate M1 's/< user_limit;/<= user_limit;/'
# M2: nothing is refused.
mutate M2 's/return kern_tls_control_from_pointer\(value\) < user_limit;/(void)user_limit; return 1;/'
# M3: the value is compared instead of the control block.
mutate M3 's/kern_tls_control_from_pointer\(value\) < user_limit/value < user_limit/'
# M4: everything but 0 is refused.
mutate M4 's/kern_tls_control_from_pointer\(value\) < user_limit/value == 0/'
# M5: the comparison is turned round.
mutate M5 's/< user_limit;/>= user_limit;/'
# M6: the limit is taken a page too high.
mutate M6 's/< user_limit;/< user_limit + 4096;/'

echo "survived: $survived"
[ $survived -eq 0 ]
