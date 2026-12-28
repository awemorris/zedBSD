#!/bin/sh
# Builds tests/ufs-write-cg-shortage-host-test.c and runs it: a cylinder
# group written with the memory gone at each pin of a write, on a volume
# with the batched journal, and a superblock write the device refuses on one
# without a journal.  fsck reads the volume after each case.
#
#   sh tests/ufs-write-cg-shortage-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from and UFS (default: src/kern/fs/ufs.c
# of TREE) the file system to test.  mkfs and fsck are built for the host.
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-write-cg.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# The volumes, fsck and build_test(), with the file system's pins wrapped.
. "$ROOT/tests/ufs-short-memory-volume.sh"
TEST_FLAGS=-Wl,--wrap=buf_write_pinned
if ! build_test "$ROOT/tests/ufs-write-cg-shortage-host-test.c" "$WORK/writecg" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

# Each scenario on a fresh copy of its volume.
status=0
for pair in each-pin:plain superblock-error:plain; do
	name=${pair%%:*}
	cp "$WORK/${pair#*:}.img" "$WORK/$name.img" || exit 1
	if CG_FSCK="$WORK/fsck" CG_DUMP="$WORK/$name-dump.img" ASAN_OPTIONS=detect_leaks=0 \
	    timeout 600 "$WORK/writecg" "$name" "$WORK/$name.img" >"$WORK/$name.log" 2>&1; then
		echo "$name: PASS"
	else
		echo "$name: FAIL (see $WORK/$name.log)"
		status=1
	fi
done
if [ "$status" -ne 0 ]; then
	echo "ufs-write-cg-shortage-host-test: FAIL"
	exit 1
fi
echo "ufs-write-cg-shortage-host-test: PASS"
