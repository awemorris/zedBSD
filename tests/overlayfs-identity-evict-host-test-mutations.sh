#!/bin/sh
# Mutation check of tests/overlayfs-identity-evict-host-test.c (BUG-899).
#
#   sh tests/overlayfs-identity-evict-host-test-mutations.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under build/tmp each run, and
# its path is printed.  A WORKDIR must be one that holds no result of an earlier run.
#
# Each mutation changes one thing in a copy of src/kern/fs/overlayfs.c; the test must FAIL for
# it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any mutation survived, did not
# apply, or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/overlayfs-identity-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0

mutate() {
	id=$1
	expr=$2
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	cp "$ROOT/src/kern/fs/overlayfs.c" "$WORK/$id/overlayfs.c"
	/usr/bin/perl -0pi -e "$expr" "$WORK/$id/overlayfs.c"
	if cmp -s "$ROOT/src/kern/fs/overlayfs.c" "$WORK/$id/overlayfs.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	OVERLAY_SOURCE="$WORK/$id/overlayfs.c" sh "$ROOT/tests/overlayfs-identity-evict-host-test.sh" \
	    >"$WORK/$id/run.log" 2>&1
	status=$?
	if grep -q 'FAIL (build\|FAIL (warning' "$WORK/$id/run.log"; then
		echo "$id: DID NOT BUILD (see $WORK/$id/run.log)"
		survived=$((survived + 1))
	elif [ "$status" -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 -E '^FAIL|ERROR|runtime error' "$WORK/$id/run.log"))"
	fi
}

# M1: the retry loop is gone: a full identity table is never relieved.
mutate M1 's/\tfor \(tries = 0; error == ENOSPC && tries < OVERLAY_EVICT_TRIES; tries\+\+\) \{\n.*?\n\t\}\n/\t(void)tries;\n\t(void)overlay_evict_unused;\n/s'

# M2: an inode is given back without looking at its references, with no inode_free.
mutate M2 's/(\t\t    inode->i_data == NULL \|\|\n)\t\t    refcount_load\(&inode->i_refs\) != 1 \|\|\n/$1/; s/\t\tinode_free\(inode\);\n(\t\tmutex_lock\(&overlay_table_lock\);\n\t\tfreed = !overlay_inodes\[i\]\.used;)/\t\toverlay_reclaim(inode);\n\t\toverlay_free_inode(inode);\n$1/'

# M3: a table full of identities in use is still reported as ENOSPC.
mutate M3 's/\tif \(error == ENOSPC && overlay_numbers_left\(state\)\)\n\t\terror = ENFILE;\n/\t(void)overlay_numbers_left;\n/'

# M4: the eviction takes the inodes of the other mounts instead of this one.
mutate M4 's/inode->i_mount != state->owner \|\|/inode->i_mount == state->owner ||/'

if [ "$survived" -ne 0 ]; then
	echo "overlayfs-identity-evict-host-test-mutations: FAIL"
	exit 1
fi
echo "overlayfs-identity-evict-host-test-mutations: PASS"
