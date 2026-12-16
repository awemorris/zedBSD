#!/bin/sh
# Mutation check of tests/arm64-watch-policy-host-test.c.
#
#   sh tests/arm64-watch-policy-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/arm64/watch-policy.h;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if the unchanged header does not pass
# or any mutation survived, did not apply or did not build.  The
# directories under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/arm64-watch-policy-mut}
SRC=src/hal/arm64/watch-policy.h
TEST=tests/arm64-watch-policy-host-test.c
mkdir -p "$WORK"
survived=0
n=0

# prepare ID: copies the header and the test under WORK/ID.
prepare() {
	id=$1
	mkdir -p "$WORK/$id/src/hal/arm64" "$WORK/$id/tests"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/$TEST" "$WORK/$id/$TEST"
}

# build ID: compiles the test of the copy; returns nonzero if it does not build.
build() {
	id=$1
	cc -std=gnu11 -O1 -Wall -Wextra -Werror -I"$ROOT/include" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/$TEST" -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1
}

# The unchanged header must pass first.
prepare U0
if ! build U0; then
	echo "U0: DID NOT BUILD (see $WORK/U0/build.log)"
	exit 1
fi
if ! timeout 60 "$WORK/U0/test" >"$WORK/U0/run.log" 2>&1; then
	echo "U0: the unchanged header FAILED (see $WORK/U0/run.log)"
	exit 1
fi
echo "U0: PASS (unchanged header)"

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	prepare "$id"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! build "$id"; then
		echo "$id: DID NOT BUILD (see $WORK/$id/build.log)"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: the self check is still drawn after the hand-over.
mutate M1 's/\tif \(handed != 0U\)\n\t\treturn 0;/\tif (handed != 0U \&\& kind != ARM64_WATCH_REPORT_SELF)\n\t\treturn 0;/'
# M2: the look at the others is drawn after the hand-over.
mutate M2 's/\tif \(handed != 0U\)\n\t\treturn 0;/\tif (handed != 0U \&\& kind != ARM64_WATCH_REPORT_OTHERS)\n\t\treturn 0;/'
# M3: the fatal stop is refused after the hand-over.
mutate M3 's/(\tif \(kind == ARM64_WATCH_REPORT_FATAL\)\n\t\treturn )1;/${1}handed == 0U;/'
# M4: the self check is refused before the hand-over.
mutate M4 's/\tif \(handed != 0U\)\n\t\treturn 0;/\tif (handed != 0U || kind == ARM64_WATCH_REPORT_SELF)\n\t\treturn 0;/'
# M5: the hand-over is not looked at: every kind is drawn.
mutate M5 's/\tif \(handed != 0U\)\n\t\treturn 0;/\tif (handed != 0U \&\& 0)\n\t\treturn 0;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
