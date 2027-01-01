#!/bin/sh
# Mutation check of tests/pipe-poll-host-test.c (src/kern/vfs/pipe.c).
#
#   sh tests/pipe-poll-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of pipe.c; the test, built against
# the copy, must FAIL.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived, did not apply or did not
# build.  The unmutated source must pass first.  The tree's sources are not
# changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/pipe-poll-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

PIPE=$ROOT/src/kern/vfs/pipe.c

# apply OUT OLD NEW: writes a copy of pipe.c with the only OLD replaced by NEW.
apply() {
	SRC=$PIPE OUT=$1 OLD=$2 NEW=$3 /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if s.count(os.environ["OLD"]) != 1:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"]))
'
}

# build SOURCE OUTDIR: builds the test against the given pipe.c.
build() {
	cc -std=c99 -O1 -Wall -Wextra -Werror -I"$ROOT/include" -I"$ROOT/src" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -DPIPE_POLL_TEST_PIPE_SOURCE="\"$1\"" \
	    "$ROOT/tests/pipe-poll-host-test.c" -o "$2/test" >"$2/build.log" 2>&1
}

# mutate ID OLD NEW: mutates pipe.c and runs the test.
mutate() {
	n=$((n + 1))
	mkdir -p "$WORK/$1"
	if ! apply "$WORK/$1/pipe.c" "$2" "$3"; then
		echo "$1: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if ! build "$WORK/$1/pipe.c" "$WORK/$1"; then
		echo "$1: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$1/test" >"$WORK/$1/run.log" 2>&1; then
		echo "$1: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$1: KILLED"
	fi
}

# The unmutated source passes.
mkdir -p "$WORK/base"
if ! build "$PIPE" "$WORK/base"; then
	echo "unmutated test does not build"
	cat "$WORK/base/build.log"
	exit 1
fi
if ! timeout 60 "$WORK/base/test" >"$WORK/base/run.log" 2>&1; then
	echo "unmutated test fails"
	cat "$WORK/base/run.log"
	exit 1
fi

ROOM='else if (KERN_PIPE_CAPACITY - pipe->used >= KERN_PIPE_BUF)'

# M1: any room at all makes the write end ready.
mutate M1 "$ROOM" 'else if (pipe->used < KERN_PIPE_CAPACITY)'
# M2: room for exactly PIPE_BUF bytes is not enough.
mutate M2 "$ROOM" 'else if (KERN_PIPE_CAPACITY - pipe->used > KERN_PIPE_BUF)'
# M3: one byte less than PIPE_BUF is enough.
mutate M3 "$ROOM" 'else if (KERN_PIPE_CAPACITY - pipe->used >= KERN_PIPE_BUF - 1U)'
# M4: only an empty pipe takes a write.
mutate M4 "$ROOM" 'else if (pipe->used == 0)'
# M5: a write end without readers is ready.
mutate M5 '		if (pipe->readers == 0)
			result |= POLLERR;
		else if' '		if'
# M6: the conditions are reported without being asked for.
mutate M6 'result |= events & (POLLOUT | POLLWRNORM);' 'result |= (POLLOUT | POLLWRNORM);'
# M7: a short write takes the room there is.
mutate M7 'length <= KERN_PIPE_BUF && done == 0' 'length < 1U && done == 0'
# M8: a write one byte longer than PIPE_BUF is whole or nothing too.
mutate M8 'length <= KERN_PIPE_BUF && done == 0' 'length <= KERN_PIPE_BUF + 1U && done == 0'
# M9: a write that took nothing tells of a change.
mutate M9 'if (done != before) {' 'if (done != before || done == 0) {'
# M10: a read that took nothing tells of a change.
mutate M10 '		if (done != 0) {
			waitq_wake_all(&pipe->write_waitq);' '		if (done != 0 || pipe->used == 0) {
			waitq_wake_all(&pipe->write_waitq);'
# M11: a write tells of no change at all.
mutate M11 'if (done != before) {' 'if (done != before && done > length) {'

echo "pipe-poll-host-test-mutations: $((n - survived)) of $n killed"
[ "$survived" -eq 0 ]
