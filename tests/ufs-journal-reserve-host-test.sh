#!/bin/sh
# Builds tests/ufs-journal-reserve-host-test.c and runs it: a journalled
# volume with the memory of its cache lines, its heap, or both refused, from
# one thread or many.  fsck reads the volumes it leaves.
#
#   sh tests/ufs-journal-reserve-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from and UFS (default: src/kern/fs/ufs.c
# of TREE) the file system to test.  mkfs and fsck are built for the host.
# SCENARIOS (default: all) names the scenarios to run.
#
# Without a WORKDIR a new directory is made under build/tmp each run, and its
# path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
UFS=${UFS:-$TREE/src/kern/fs/ufs.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-reserve.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# The volumes, fsck and build_test().
. "$ROOT/tests/ufs-short-memory-volume.sh"
TEST_FLAGS="-pthread -Wl,--wrap=buf_reserve_open -Wl,--wrap=buf_reserve_sleep -Wl,--wrap=buf_reserve_wake"
if ! build_test "$ROOT/tests/ufs-journal-reserve-host-test.c" "$WORK/reserve" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

# Each scenario on a fresh copy of its volume, the commit on 4 KiB blocks.
status=0
all="cache-own cache-lru cache-wait begin-lines chmods mixed commit4k mount writes storm pageout indirect-short neighbour"
for name in ${SCENARIOS:-$all}; do
	volume=plain
	[ "$name" = commit4k ] && volume=4kn
	[ "$name" = indirect-short ] && volume=4kn
	mkdir -p "$WORK/$name.d"
	cp "$WORK/$volume.img" "$WORK/$name.img" || exit 1
	if RESERVE_VOLUME=$volume RESERVE_FSCK="$WORK/fsck" RESERVE_WORK="$WORK/$name.d" \
	    ASAN_OPTIONS=detect_leaks=0 \
	    timeout 900 "$WORK/reserve" "$name" "$WORK/$name.img" >"$WORK/$name.log" 2>&1; then
		echo "$name: PASS"
	else
		echo "$name: FAIL (see $WORK/$name.log)"
		status=1
	fi
done
if [ "$status" -ne 0 ]; then
	echo "ufs-journal-reserve-host-test: FAIL"
	exit 1
fi
echo "ufs-journal-reserve-host-test: PASS"
