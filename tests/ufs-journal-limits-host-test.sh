#!/bin/sh
# Builds tests/ufs-journal-limits-host-test.c and runs it: the batched
# journal's limits of ranges and payload on a volume of 4096-byte blocks and
# on one of 512-byte blocks, each commit replayed after a power cut; and a
# commit of unaligned slots with the heap refused.
#
#   sh tests/ufs-journal-limits-host-test.sh [WORKDIR]
#
# BASE, when set, names another tree (a git archive of src, include,
# userland/base/mkfs and fsck): the commits each tree's kernel leaves on a
# 4096-byte volume are replayed by the other.
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from; the file system is its ufs.c, built
# through tests/ufs-journal-limits-shim.c.  mkfs and fsck are built for the
# host.
#
# Without a WORKDIR a new directory is made under build/tmp each run, and its
# path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
UFS=$ROOT/tests/ufs-journal-limits-shim.c
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-limits.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# The volumes, fsck and build_test().
. "$ROOT/tests/ufs-short-memory-volume.sh"
TEST_FLAGS=-pthread
if ! build_test "$ROOT/tests/ufs-journal-limits-host-test.c" "$WORK/limits" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

# Each volume, fsck after it.
status=0
for pair in 4kn:4kn 512:plain unaligned:4kn; do
	name=${pair%%:*}
	cp "$WORK/${pair#*:}.img" "$WORK/run-$name.img" || exit 1
	if LIMITS_VOLUME=${pair#*:} ASAN_OPTIONS=detect_leaks=0 \
	    timeout 600 "$WORK/limits" "$name" "$WORK/run-$name.img" >"$WORK/$name.log" 2>&1; then
		echo "$name: PASS"
	else
		echo "$name: FAIL (see $WORK/$name.log)"
		status=1
	fi
done
# The commits of each kernel replayed by the other.
if [ -n "${BASE:-}" ]; then
	new_tree=$TREE
	TREE=$BASE
	TEST_FLAGS="-pthread -DLIMITS_OTHER_KERNEL"
	if ! build_test "$ROOT/tests/ufs-journal-limits-host-test.c" "$WORK/limits-base" >"$WORK/build-base.log" 2>&1; then
		echo "BUILD FAILED (see $WORK/build-base.log)"
		exit 1
	fi
	TREE=$new_tree
	for pair in limits-base:limits limits:limits-base; do
		writer=${pair%%:*}
		reader=${pair#*:}
		cp "$WORK/4kn.img" "$WORK/run-cross.img" || exit 1
		if LIMITS_VOLUME=4kn LIMITS_CUT="$WORK/cut-$writer.img" ASAN_OPTIONS=detect_leaks=0 \
		    timeout 600 "$WORK/$writer" cut "$WORK/run-cross.img" >"$WORK/cut-$writer.log" 2>&1 &&
		    LIMITS_VOLUME=4kn LIMITS_CUT="$WORK/cut-$writer.img" ASAN_OPTIONS=detect_leaks=0 \
		    timeout 600 "$WORK/$reader" replay "$WORK/cut-$writer.img" >"$WORK/replay-$writer.log" 2>&1 &&
		    ! grep -q 'did not finish' "$WORK/replay-$writer.log"; then
			echo "$writer to $reader: PASS"
		else
			echo "$writer to $reader: FAIL (see $WORK/cut-$writer.log and $WORK/replay-$writer.log)"
			status=1
		fi
	done
fi
if [ "$status" -ne 0 ]; then
	echo "ufs-journal-limits-host-test: FAIL"
	exit 1
fi
echo "ufs-journal-limits-host-test: PASS"
