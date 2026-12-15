#!/bin/sh
# Mutation check of tests/devfs-attr-host-test.c.
#
#   sh tests/devfs-attr-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/dev/devfs-attr.c; the test,
# built against the copy, must FAIL.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not apply.
# The unmutated source must PASS first.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/dev/devfs-attr.c
WORK=${1:-${TMPDIR:-/tmp}/devfs-attr-mut}
mkdir -p "$WORK"
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it; the status is the test's.
build_run() {
	cc -std=c99 -O1 -Wall -Wextra -Werror -I"$ROOT/include" -I"$ROOT/src" \
		-DDEVFS_ATTR_TEST_SOURCE="\"$2\"" "$ROOT/tests/devfs-attr-host-test.c" -o "$WORK/$1" >"$WORK/$1.log" 2>&1 || return 2
	"$WORK/$1" >>"$WORK/$1.log" 2>&1
}

# mutate ID OLD NEW: replaces the first OLD (an exact string) with NEW in a copy and runs the test.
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
	if build_run "$id" "$WORK/$id.c"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

build_run base "$SRC" || { echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

# M1: a limit of 32 records, as the old fixed table had.
mutate M1 'spare = kern_calloc(1, sizeof(*spare));' 'static int made; spare = (++made > 32) ? NULL : kern_calloc(1, sizeof(*spare));'
# M2: the permission bits are not masked.
mutate M2 'record->attr.mode = *mode & DEVFS_ATTR_MODE_MASK;' 'record->attr.mode = *mode;'
# M3: the first record's mode keeps the file type bits.
mutate M3 'spare->attr.mode &= DEVFS_ATTR_MODE_MASK;' ''
# M4: no second search after the allocation (a rival's record is duplicated).
mutate M4 '	record = devfs_attr_find(rdev);
	if (record != NULL) {
		devfs_attr_apply(record, uid, gid, mode, result);
		spin_unlock_irqrestore(&devfs_attr_lock, irq);

		/* The other' '	record = NULL;
	if (record != NULL) {
		devfs_attr_apply(record, uid, gid, mode, result);
		spin_unlock_irqrestore(&devfs_attr_lock, irq);

		/* The other'
# M5: a failed allocation is not reported.
mutate M5 'if (spare == NULL)
		return ENOMEM;' 'if (spare == NULL)
		return 0;'
# M6: an update that finds a record gives a new one anyway (allocates every time).
mutate M6 '	record = devfs_attr_find(rdev);
	if (record != NULL) {
		devfs_attr_apply(record, uid, gid, mode, result);
		spin_unlock_irqrestore(&devfs_attr_lock, irq);

		/* Succeeded: the existing record was changed. */' '	record = NULL;
	if (record != NULL) {
		devfs_attr_apply(record, uid, gid, mode, result);
		spin_unlock_irqrestore(&devfs_attr_lock, irq);

		/* Succeeded: the existing record was changed. */'

echo "mutations: $n, survived: $survived"
[ "$survived" -eq 0 ]
