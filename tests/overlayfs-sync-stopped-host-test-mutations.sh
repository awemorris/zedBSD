#!/bin/sh
# Mutation check of tests/overlayfs-sync-stopped-host-test.c.
#
#   sh tests/overlayfs-sync-stopped-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/fs/overlayfs.c;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and
# exits 1 if any mutation survived, did not apply, or did not build.
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/overlayfs-sync-stopped-mut.XXXXXX")}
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
	OVERLAY_SOURCE="$WORK/$id/overlayfs.c" sh "$ROOT/tests/overlayfs-sync-stopped-host-test.sh" \
	    >"$WORK/$id/run.log" 2>&1
	status=$?
	if grep -q 'FAIL (build' "$WORK/$id/run.log"; then
		echo "$id: DID NOT BUILD (see $WORK/$id/run.log)"
		survived=$((survived + 1))
	elif [ "$status" -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 -E '^FAIL|ERROR|runtime error' "$WORK/$id/run.log"))"
	fi
}

# M1: never marks loss_told (neither on EIO/EROFS from upper nor on journal's own EIO).
mutate M1 's/atomic_compare_exchange\(&state->loss_told, &expected, 1U\)/((void)expected, (void)state, 1)/; s/atomic_store_release\(&state->loss_told, 1U\);/(void)state;/'

# M2: does not report EIO when upper already returned 0 (silently returns 0).
mutate M2 's/if \(claimed\)\n\t\t\t\terror = EIO;/if (claimed \&\& 0)\n\t\t\t\terror = EIO;/'

# M3: does not record loss_told when upper returned EIO/EROFS (reports an extra EIO on next sync).
mutate M3 's/atomic_store_release\(&state->loss_told, 1U\);/(void)state;/'

# M4: marks loss_told even on transient ENOMEM from upper.
mutate M4 's/else if \(error == EIO \|\| error == EROFS\)/else if (error != 0)/'

if [ "$survived" -ne 0 ]; then
	echo "overlayfs-sync-stopped-host-test-mutations: FAIL"
	exit 1
fi
echo "overlayfs-sync-stopped-host-test-mutations: PASS"
