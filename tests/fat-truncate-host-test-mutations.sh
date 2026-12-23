#!/bin/sh
# Mutation check of tests/fat-truncate-host-test.c (src/kern/fs/fat.c).
#
#   sh tests/fat-truncate-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of fat.c; the test, built against
# the copy, must FAIL.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived, did not apply or did not
# build.  The unmutated source must pass first.  The tree's sources are not
# changed and nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/fat-truncate-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

FAT=$ROOT/src/kern/fs/fat.c

# apply OUT OLD NEW: writes a copy of fat.c with the only OLD replaced by NEW.
apply() {
	SRC=$FAT OUT=$1 OLD=$2 NEW=$3 /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if s.count(os.environ["OLD"]) != 1:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"]))
'
}

# mutate ID OLD NEW: mutates fat.c and runs the test.
mutate() {
	n=$((n + 1))
	mkdir -p "$WORK/$1"
	if ! apply "$WORK/$1/fat.c" "$2" "$3"; then
		echo "$1: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/fat-truncate-host-test.sh" "$WORK/$1" "$WORK/$1/fat.c" >"$WORK/$1/run.log" 2>&1; then
		echo "$1: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL ' "$WORK/$1/run.log"; then
		echo "$1: KILLED"
	else
		echo "$1: DID NOT BUILD OR RUN"
		survived=$((survived + 1))
	fi
}

# The unmutated source passes.
mkdir -p "$WORK/base"
if ! sh "$ROOT/tests/fat-truncate-host-test.sh" "$WORK/base" >"$WORK/base/run.log" 2>&1; then
	echo "unmutated test fails"
	cat "$WORK/base/run.log"
	exit 1
fi

CHECK='	if (!last && !valid)
		return EIO;

	/* The kept part'

# M1: a chain that goes on past the last kept cluster is refused.
mutate M1 "$CHECK" '	if (!(last && !valid))
		return EIO;

	/* The kept part'
# M2: the last kept cluster does not become the end of its chain.
mutate M2 'result = fat_raw_set_cluster(file->mount, keep,
					     fat_raw_end_of_chain(fat));' 'result = 0;'
# M3: the tail is not given back.
mutate M3 'result = fat_raw_free_chain(file->mount, tail);' 'result = 0;'
# M4: a length that ends on a cluster boundary keeps one cluster more.
mutate M4 'keep_index = ((uint32_t)size - 1U) / cluster_bytes;' 'keep_index = (uint32_t)size / cluster_bytes;'

echo "fat-truncate-host-test-mutations: $((n - survived)) of $n killed"
[ "$survived" -eq 0 ]
