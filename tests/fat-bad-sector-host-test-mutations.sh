#!/bin/sh
# Mutation check of the fsync of a stopped FAT volume, run with the scenario
# fat-stopped-fsync of tests/fat-bad-sector-host-test.c.
#
#   sh tests/fat-bad-sector-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/fs/fat.c; the scenario
# named for it must FAIL.  Prints `NAME: KILLED` or `NAME: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not apply.
# The unmutated copy must PASS first.
#
# No file of the tree is changed and nothing is removed: without a WORKDIR a
# new directory is made under build/tmp each run.  A WORKDIR given by name
# must not exist yet.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir "$WORK" || exit 1
else
	WORK=$(mktemp -d "$ROOT/build/tmp/fat-bad-sector-mut.XXXXXX") || exit 1
fi
echo "work directory: $WORK"
COPY=$WORK/copy
F=src/kern/fs/fat.c
survived=0
n=0

# The copy the mutations are made in; fat.c reads its headers from its own directory.
mkdir -p "$COPY/src/kern/fs"
cp "$ROOT/$F" "$COPY/$F"

# run_test NAME SCENARIO...: runs the scenarios against the copy.
run_test() {
	label=$1
	shift
	FAT=$COPY/$F sh "$ROOT/tests/fat-bad-sector-host-test.sh" "$WORK/$label" "$@" >"$WORK/$label.log" 2>&1
}

# mutate ID PERL-EXPRESSION SCENARIO...: applies the expression to the copy,
# runs the scenarios, and expects each of them to fail.
mutate() {
	id=$1
	expr=$2
	shift 2
	n=$((n + 1))
	if ! perl -0pi -e "$expr" "$COPY/$F" || cmp -s "$ROOT/$F" "$COPY/$F"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		cp "$ROOT/$F" "$COPY/$F"
		return
	fi
	run_test "$id" "$@"
	missed=""
	for name in "$@"; do
		grep -q "^$name: FAIL" "$WORK/$id.log" || missed="$missed $name"
	done
	if grep -q "^BUILD FAILED" "$WORK/$id.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif [ -n "$missed" ]; then
		echo "$id: SURVIVED (not failed:$missed)"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($*)"
	fi

	# Puts the copy back for the next mutation.
	cp "$ROOT/$F" "$COPY/$F"
}

if ! run_test unmutated fat-stopped-fsync; then
	echo "unmutated: FAIL (see $WORK/unmutated.log)"
	exit 1
fi
echo "unmutated: PASS"

# The stopped volume answers EROFS after it told the loss.
mutate stopped-fsync-goes-on 's/\Qerror = EROFS;\E\n\t\} else if \(file->f_inode != NULL &&/error = 0;\n\t} else if (file->f_inode != NULL &&/' fat-stopped-fsync

# A volume mounted read-only is left as it was.
mutate readonly-mount-refused 's/\Q&& (file->f_inode->i_mount->m_flags & MOUNT_READ_ONLY) == 0)\E/)/' fat-stopped-fsync

if [ "$survived" -ne 0 ]; then
	echo "fat-bad-sector-host-test-mutations: $survived of $n survived or did not apply"
	exit 1
fi
echo "fat-bad-sector-host-test-mutations: $n of $n KILLED"
