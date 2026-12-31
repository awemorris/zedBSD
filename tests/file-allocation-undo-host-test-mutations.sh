#!/bin/sh
# Mutation check of tests/file-allocation-undo-host-test.c: each mutation
# changes one thing in a copy of src/kern/vfs/file.c, and the test must fail.
#
#   sh tests/file-allocation-undo-host-test-mutations.sh [WORKDIR]
#
# No file of the tree is changed and nothing is removed: without a WORKDIR a
# new directory is made under build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/file-allocation-undo-mut.XXXXXX")}
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies it to a copy and expects the test to fail.
mutate() {
	id=$1
	n=$((n + 1))
	cp "$ROOT/src/kern/vfs/file.c" "$WORK/$id.c"
	if ! perl -0pi -e "$2" "$WORK/$id.c" || cmp -s "$ROOT/src/kern/vfs/file.c" "$WORK/$id.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
	elif FILE_C=$WORK/$id.c sh "$ROOT/tests/file-allocation-undo-host-test.sh" "$WORK/$id" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q "^BUILD FAILED" "$WORK/$id.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

if ! sh "$ROOT/tests/file-allocation-undo-host-test.sh" "$WORK/unmutated" >"$WORK/unmutated.log" 2>&1; then
	echo "the unmutated copy does not pass (see $WORK/unmutated.log)"
	exit 1
fi
mutate no-align 's/if \(inode->i_size > old_size\)\n\t\t\tinode->i_size = old_size;/(void)0;/'
mutate always-align 's/if \(inode->i_size > old_size\)\n(\t\t\tinode->i_size = old_size;)/$1/'

echo "$((n - survived)) of $n mutations killed"
if [ "$survived" -ne 0 ]; then
	exit 1
fi
